//
// Moonlit Client - self-hosted Code Builder WebView (WebView2)
// See codebuilder_webview.hpp for the why. No WebView2 SDK
// headers are available to this build, so the COM interfaces
// are called through hand-written vtables with only the slots
// we use. Slot indices were verified against the WebView2 IDL
// (Microsoft.Web.WebView2 1.0.2739.15) and the ICoreWebView2 /
// ICoreWebView2Controller vtable layouts:
//
//   ICoreWebView2Environment: CreateCoreWebView2Controller = 3
//   ICoreWebView2Controller:  put_IsVisible 4, put_Bounds 6,
//     MoveFocus 12, add_AcceleratorKeyPressed 19,
//     NotifyParentWindowPositionChanged 23, Close 24,
//     get_CoreWebView2 25
//   ICoreWebView2: get_Settings 3, get_Source 4, Navigate 5,
//     add_NavigationCompleted 15, add_ProcessFailed 25,
//     AddScriptToExecuteOnDocumentCreated 27, ExecuteScript 29,
//     PostWebMessageAsJson 32, add_WebMessageReceived 34
//   ICoreWebView2Settings: put_IsScriptEnabled 4,
//     put_IsWebMessageEnabled 6, put_IsStatusBarEnabled 10,
//     put_AreDevToolsEnabled 12
//   WebMessageReceivedEventArgs: get_Source 3,
//     get_WebMessageAsJson 4
//   NavigationCompletedEventArgs: get_IsSuccess 3,
//     get_WebErrorStatus 4
//   AcceleratorKeyPressedEventArgs: get_KeyEventKind 3,
//     get_VirtualKey 4, get_KeyEventLParam 5,
//     get_PhysicalKeyStatus 6, get_Handled 7, put_Handled 8
//
// Every failure path logs and degrades to "blank game screen",
// never to a crash: the loader is found dynamically, HRESULTs
// are checked, and the window/control live on their own STA
// thread so a WebView2 hang cannot stall the game thread.
//
#include "codebuilder_webview.hpp"
#include "codebuilder_companion.hpp"

#include <algorithm>
#include <cctype>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <sstream>
#include <cmath>
#include <cstdlib>
#include <thread>
#include <utility>
#include <vector>

#include <windows.h>
#include <objbase.h>

#include "../core/log.hpp"
#include "chatinput.hpp"
#include "overlay.hpp"
#include "window.hpp"

namespace mc::cbwebview {
    namespace {

        // -------------------------------------------------- COM glue
        struct ComObj {
            void** vtbl;
        };

        template <typename Fn>
        Fn slot(void* obj, int index) {
            auto* o = static_cast<ComObj*>(obj);
            return reinterpret_cast<Fn>(o->vtbl[index]);
        }

        void comRelease(void*& obj) {
            if (!obj) return;
            using Fn = ULONG(STDMETHODCALLTYPE*)(void*);
            slot<Fn>(obj, 2)(obj);
            obj = nullptr;
        }

        void comAddRef(void* obj) {
            if (!obj) return;
            using Fn = ULONG(STDMETHODCALLTYPE*)(void*);
            slot<Fn>(obj, 1)(obj);
        }

        std::wstring widen(const std::string& s) {
            if (s.empty()) return {};
            const int n = MultiByteToWideChar(
                CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                nullptr, 0);
            if (n <= 0) return {};
            std::wstring out(static_cast<std::size_t>(n), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, s.data(),
                                static_cast<int>(s.size()), out.data(),
                                n);
            return out;
        }

        std::string narrow(const wchar_t* s) {
            if (!s || !*s) return {};
            const int n = WideCharToMultiByte(
                CP_UTF8, 0, s, -1, nullptr, 0, nullptr, nullptr);
            if (n <= 1) return {};
            std::string out(static_cast<std::size_t>(n - 1), '\0');
            WideCharToMultiByte(CP_UTF8, 0, s, -1, out.data(), n,
                                nullptr, nullptr);
            return out;
        }

        std::string hrStr(HRESULT hr) {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "0x%08lx",
                          static_cast<unsigned long>(hr));
            return buf;
        }

        // -------------------------------------------- shared state
        constexpr UINT kWmShow = WM_APP + 0x41;
        constexpr UINT kWmHide = WM_APP + 0x42;
        constexpr UINT kWmExec = WM_APP + 0x43;  // ExecuteScript log
        constexpr UINT_PTR kTimerId = 1;

        std::mutex              g_mutex;
        std::thread             g_thread;
        DWORD                   g_threadId{0};
        HWND                    g_hwnd{nullptr};
        std::atomic<bool>       g_visible{false};
        std::atomic<bool>       g_stop{false};
        std::string             g_pendingUrl;   // under g_mutex
        std::vector<std::string> g_ipcQueue;    // under g_mutex
        std::vector<std::wstring> g_execQueue;  // under g_mutex
        // Agent commandRequest -> AgentCommand completion mapping.
        // First = requestId, second = legacy command name MakeCode sent.
        std::mutex g_pendingAgentMutex;
        std::vector<std::pair<std::string, std::string>> g_pendingAgent;
        // MakeCode's Code Builder runtime detects its protocol from
        // geteduclientinfo: header.version > 1 selects its 2.X path
        // (commandLine requests + header.messagePurpose
        // "action:agent" for agent blocks). The native companion
        // commandResponse carries 0x1050000, the same value as the
        // page's protocolVersion query parameter.
        constexpr int kMakeCodeHostProtocolVersion = 0x1050000;
        // Event subscriptions from command/sendToHost
        // messagePurpose=subscribe (PlayerMessage & friends).
        // Written on the STA thread, read on the chat-send
        // thread, hence atomics + its own mutex for the list.
        std::mutex               g_subMutex;
        std::vector<std::string> g_subscriptions;  // lower-case
        std::atomic<bool>        g_playerMessageSubscribed{false};
        std::atomic<bool>        g_blockPlacedSubscribed{false};
        std::atomic<bool>        g_positionSubscribed{false};
        std::atomic<unsigned long long> g_lastPositionSentMs{0};
        struct PlacedEvent { std::string id; int aux; };
        std::mutex               g_placedMutex;
        std::vector<PlacedEvent> g_placedQueue;
        std::atomic<bool>        g_chatListenerRegistered{false};

        // STA-thread-only state (never touched elsewhere).
        void*       g_env{nullptr};
        void*       g_controller{nullptr};
        void*       g_webview{nullptr};
        HMODULE     g_loader{nullptr};
        std::string g_currentUrl;
        bool        g_envRequested{false};
        bool        g_wantVisible{false};
        wchar_t     g_className[96] = L"MoonlitCbWebView";

        void queueIpc(std::string msg) {
            std::scoped_lock lock(g_mutex);
            if (g_ipcQueue.size() < 256)
                g_ipcQueue.push_back(std::move(msg));
        }

        // --------------------------------- IPC response helpers
        // The editor talks to the host through the Education
        // bridge JS: JS -> host is postMessage(hostCommand,
        // methodName, payloadString), host -> JS is
        // window.ipcRenderer.responseFromApp(jsonString,
        // eventName) (plus ipcCodeScreenRenderer.onShow/onHide).
        // The payload of command/sendToHost is the Bedrock
        // websocket-style envelope {header:{version,requestId,
        // messagePurpose,...},body:{...}}; the game answers
        // commandRequest with commandResponse carrying the same
        // requestId and body.statusCode/statusMessage. Without
        // any response the editor decides the host is dead and
        // reloads after a few seconds ("editor will reload").
        std::string jsonEscape(const std::string& in) {
            std::string out;
            out.reserve(in.size() + 8);
            for (unsigned char c : in) {
                switch (c) {
                case '"': out += "\\\""; break;
                case '\\': out += "\\\\"; break;
                case '\n': out += "\\n"; break;
                case '\r': out += "\\r"; break;
                case '\t': out += "\\t"; break;
                case '\b': out += "\\b"; break;
                case '\f': out += "\\f"; break;
                default:
                    if (c < 0x20) {
                        char buf[8];
                        std::snprintf(buf, sizeof(buf),
                                      "\\u%04x", c);
                        out += buf;
                    } else {
                        out += static_cast<char>(c);
                    }
                }
            }
            return out;
        }

        // Minimal JSON string-field extractor: finds "key" then
        // parses the following string literal (with escapes).
        // Returns false when absent or not a string (e.g. null).
        bool jsonStringField(const std::string& json,
                             const char* key, std::string& out,
                             std::size_t startPos = 0) {
            const std::string needle =
                std::string("\"") + key + "\"";
            std::size_t pos = startPos;
            while (true) {
                pos = json.find(needle, pos);
                if (pos == std::string::npos) return false;
                std::size_t i = pos + needle.size();
                while (i < json.size() &&
                       (json[i] == ' ' || json[i] == '\t' ||
                        json[i] == '\n' || json[i] == '\r'))
                    ++i;
                if (i >= json.size() || json[i] != ':') {
                    pos += needle.size();
                    continue;
                }
                ++i;
                while (i < json.size() &&
                       (json[i] == ' ' || json[i] == '\t' ||
                        json[i] == '\n' || json[i] == '\r'))
                    ++i;
                if (i >= json.size() || json[i] != '"')
                    return false;  // null / number / object
                ++i;
                out.clear();
                while (i < json.size()) {
                    const char c = json[i++];
                    if (c == '"') return true;
                    if (c != '\\' || i >= json.size()) {
                        out += c;
                        continue;
                    }
                    const char e = json[i++];
                    switch (e) {
                    case 'n': out += '\n'; break;
                    case 'r': out += '\r'; break;
                    case 't': out += '\t'; break;
                    case 'b': out += '\b'; break;
                    case 'f': out += '\f'; break;
                    case '/': out += '/'; break;
                    case '\\': out += '\\'; break;
                    case '"': out += '"'; break;
                    case 'u': {
                        if (i + 4 > json.size()) return false;
                        unsigned cp = 0;
                        for (int k = 0; k < 4; ++k) {
                            const char h = json[i++];
                            cp <<= 4;
                            if (h >= '0' && h <= '9')
                                cp += unsigned(h - '0');
                            else if (h >= 'a' && h <= 'f')
                                cp += unsigned(h - 'a' + 10);
                            else if (h >= 'A' && h <= 'F')
                                cp += unsigned(h - 'A' + 10);
                            else
                                return false;
                        }
                        // Surrogate pair.
                        if (cp >= 0xD800 && cp <= 0xDBFF &&
                            i + 6 <= json.size() &&
                            json[i] == '\\' && json[i + 1] == 'u') {
                            unsigned lo = 0;
                            bool ok = true;
                            for (int k = 0; k < 4; ++k) {
                                const char h = json[i + 2 + k];
                                lo <<= 4;
                                if (h >= '0' && h <= '9')
                                    lo += unsigned(h - '0');
                                else if (h >= 'a' && h <= 'f')
                                    lo += unsigned(h - 'a' + 10);
                                else if (h >= 'A' && h <= 'F')
                                    lo += unsigned(h - 'A' + 10);
                                else
                                    ok = false;
                            }
                            if (ok && lo >= 0xDC00 && lo <= 0xDFFF) {
                                cp = 0x10000 +
                                     ((cp - 0xD800) << 10) +
                                     (lo - 0xDC00);
                                i += 6;
                            }
                        }
                        if (cp < 0x80) {
                            out += static_cast<char>(cp);
                        } else if (cp < 0x800) {
                            out += static_cast<char>(
                                0xC0 | (cp >> 6));
                            out += static_cast<char>(
                                0x80 | (cp & 0x3F));
                        } else if (cp < 0x10000) {
                            out += static_cast<char>(
                                0xE0 | (cp >> 12));
                            out += static_cast<char>(
                                0x80 | ((cp >> 6) & 0x3F));
                            out += static_cast<char>(
                                0x80 | (cp & 0x3F));
                        } else {
                            out += static_cast<char>(
                                0xF0 | (cp >> 18));
                            out += static_cast<char>(
                                0x80 | ((cp >> 12) & 0x3F));
                            out += static_cast<char>(
                                0x80 | ((cp >> 6) & 0x3F));
                            out += static_cast<char>(
                                0x80 | (cp & 0x3F));
                        }
                        break;
                    }
                    default: out += e; break;
                    }
                }
                return false;
            }
        }

        void queueExecScript(std::wstring script) {
            HWND hwnd = nullptr;
            {
                std::scoped_lock lock(g_mutex);
                if (g_execQueue.size() < 256)
                    g_execQueue.push_back(std::move(script));
                hwnd = g_hwnd;
            }
            if (hwnd) PostMessageW(hwnd, kWmExec, 0, 0);
        }

        // Host -> JS, exactly the shape the real host uses:
        // window.ipcRenderer.responseFromApp('<json>', '<event>')
        // (Education format strings; the bridge parses the JSON
        // and emits eventName with the raw string).
        void respondFromApp(const std::string& messageJson,
                            const std::string& eventName) {
            std::wstring script =
                L"(function(){try{if(window.ipcRenderer&&"
                L"window.ipcRenderer.responseFromApp)"
                L"window.ipcRenderer.responseFromApp(\"";
            script += widen(jsonEscape(messageJson));
            script += L"\",\"";
            // Arg 2 is the bridge emit name. Command responses
            // use 'responseFromApp'; events must use their
            // event name (PlayerMessage etc.) or MakeCode's
            // event listeners never fire. The 16:33 1-arg
            // change (doc 120) broke onChat/BlockPlaced that
            // had fired before; reverted 2026-12-20 16:38.
            script += widen(jsonEscape(eventName));
            script += L"\");";
            // Dual emit (2026-12-20 16:44): events still did
            // not fire with only the event-name emit, and the
            // 1-arg form broke them too. MakeCode may listen
            // centrally on 'responseFromApp' and dispatch by
            // header.eventName, so emit both names.
            if (eventName != "responseFromApp") {
                script += L"window.ipcRenderer.responseFromApp(\"";
                script += widen(jsonEscape(messageJson));
                script += L"\",\"responseFromApp\");";
            }
            script += L"}catch(e){console.error("
                      L"'moonlit responseFromApp',e);}})()";
            log::info("CodeBuilder WebView: IPC応答 event={} {}",
                      eventName,
                      messageJson.size() > 500
                          ? messageJson.substr(0, 500) + "..."
                          : messageJson);
            queueExecScript(std::move(script));
        }

        void clearPendingAgentResponses(const char* why) {
            std::vector<std::pair<std::string, std::string>> dropped;
            {
                std::scoped_lock lock(g_pendingAgentMutex);
                dropped.swap(g_pendingAgent);
            }
            if (!dropped.empty())
                log::info("CodeBuilder WebView: AgentCommand待ちを"
                          "クリアしました ({}件, {})",
                          dropped.size(), why);
        }

        void addPendingAgentResponse(const std::string& requestId,
                                     const std::string& commandName) {
            if (requestId.empty() || commandName.empty()) return;
            std::scoped_lock lock(g_pendingAgentMutex);
            for (auto& [id, name] : g_pendingAgent) {
                if (id == requestId) {
                    name = commandName;
                    return;
                }
            }
            g_pendingAgent.emplace_back(requestId, commandName);
            log::info("CodeBuilder WebView: AgentCommand待ちを登録 "
                      "requestId={} name={}",
                      requestId, commandName);
        }

        bool removePendingAgentResponse(const std::string& requestId) {
            std::scoped_lock lock(g_pendingAgentMutex);
            for (auto it = g_pendingAgent.begin();
                 it != g_pendingAgent.end(); ++it) {
                if (it->first == requestId) {
                    g_pendingAgent.erase(it);
                    return true;
                }
            }
            return false;
        }

        std::string takePendingAgentResponse(const std::string& requestId) {
            std::scoped_lock lock(g_pendingAgentMutex);
            for (auto it = g_pendingAgent.begin();
                 it != g_pendingAgent.end(); ++it) {
                if (it->first == requestId) {
                    std::string name = std::move(it->second);
                    g_pendingAgent.erase(it);
                    return name;
                }
            }
            return {};
        }

        // Decode the game's JS call: it builds a single-quoted
        // JavaScript string containing JSON, with '"' and '\' escaped.
        void unescapeJsString(const std::string& in, std::string& out) {
            out.clear();
            out.reserve(in.size());
            for (std::size_t i = 0; i < in.size(); ++i) {
                const char c = in[i];
                if (c != '\\' || i + 1 >= in.size()) {
                    out.push_back(c);
                    continue;
                }
                const char n = in[++i];
                switch (n) {
                    case '\'': out.push_back('\''); break;
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    default: out.push_back(n); break;
                }
            }
        }

        // Validate and parse the commandResponse the game's response
        // functor produced. The statement is executed verbatim; this
        // parsing only extracts the requestId/statusCode for the
        // AgentCommand event and diagnostics.
        bool parseNativeResponse(const std::string& script,
                                 std::string& requestId,
                                 int& statusCode,
                                 std::string& messagePurpose) {
            static constexpr const char kPrefix[] =
                "window.ipcRenderer.responseFromApp(";
            requestId.clear();
            statusCode = -1;
            messagePurpose.clear();
            constexpr std::size_t prefixLen =
                sizeof(kPrefix) - 1;
            if (script.size() < prefixLen + 4 ||
                script.compare(0, prefixLen, kPrefix) != 0)
                return false;
            // The native host emits
            //   window.ipcRenderer.responseFromApp('<json>');
            // Command responses, events and action:agent results all
            // arrive this way. A second (event-name) argument may be
            // appended; only the first JSON string is needed here and
            // the whole statement is executed verbatim below.
            std::size_t b = prefixLen;
            while (b < script.size() &&
                   (script[b] == ' ' || script[b] == '\t'))
                ++b;
            if (b >= script.size() ||
                (script[b] != '\'' && script[b] != '"'))
                return false;
            const char quote = script[b++];
            const std::size_t start = b;
            std::size_t e = start;
            while (e < script.size()) {
                if (script[e] == '\\') {
                    e += 2;
                    continue;
                }
                if (script[e] == quote) break;
                ++e;
            }
            if (e >= script.size() || e == start) return false;
            // The statement must be a single responseFromApp call.
            if (script.size() < 2 ||
                script.compare(script.size() - 2, 2, ");") != 0)
                return false;
            std::string json;
            unescapeJsString(script.substr(start, e - start), json);
            if (json.empty() || json.front() != '{') return false;
            auto readString = [&](const char* key) -> std::string {
                const std::string needle =
                    std::string("\"") + key + "\":\"";
                const std::size_t p = json.find(needle);
                if (p == std::string::npos) return {};
                const std::size_t rb = p + needle.size();
                const std::size_t re = json.find('"', rb);
                if (re == std::string::npos) return {};
                return json.substr(rb, re - rb);
            };
            requestId = readString("requestId");
            messagePurpose = readString("messagePurpose");
            const std::size_t sp =
                json.find("\"statusCode\":");
            if (sp != std::string::npos) {
                std::size_t i =
                    sp + sizeof("\"statusCode\":") - 1;
                while (i < json.size() &&
                       (json[i] == ' ' || json[i] == '\t'))
                    ++i;
                bool neg = false;
                if (i < json.size() &&
                    (json[i] == '-' || json[i] == '+')) {
                    neg = json[i] == '-';
                    ++i;
                }
                int value = 0;
                bool any = false;
                while (i < json.size() &&
                       json[i] >= '0' && json[i] <= '9') {
                    any = true;
                    value = value * 10 + (json[i] - '0');
                    ++i;
                }
                if (any) statusCode = neg ? -value : value;
            }
            return true;
        }

        // Unique requestId per event envelope. The zero UUID
        // used before made every event share one id; MakeCode
        // dedupes/keys pending handlers by requestId, so only
        // the first event (or none, if it arrived before the
        // handler registered) fired and AgentCommand
        // completion for the second agent block was dropped,
        // stopping the program after move/interact/destroy
        // (2026-12-20 16:52 log: createagent -> interact,
        // no requestId 11). Real host events carry a fresh
        // uuid in header.requestId.
        std::string uniqueRequestId() {
            static std::atomic<unsigned long long> counter{0};
            const unsigned long long n = ++counter;
            const unsigned long long t = GetTickCount64();
            char buf[64];
            std::snprintf(
                buf, sizeof(buf),
                "%08llx-0000-4000-8000-%012llx",
                t & 0xffffffffULL, n & 0xffffffffffffULL);
            return buf;
        }

        std::string envelopeResponse(const std::string& requestId,
                                     const std::string& purpose,
                                     const std::string& bodyJson,
                                     const std::string& eventName = {},
                                     int headerVersion = 1) {
            // Real websocket event packets carry the name in
            // header.eventName (body has no eventName field);
            // MakeCode handlers key off it. Command responses
            // have no eventName.
            return std::string(
                       "{\"header\":{\"version\":") +
                   std::to_string(headerVersion) +
                   ",\"requestId\":\"" +
                   jsonEscape(requestId.empty()
                                  ? uniqueRequestId()
                                  : requestId) +
                   (eventName.empty()
                        ? std::string{}
                        : "\",\"eventName\":\"" +
                              jsonEscape(eventName)) +
                   "\",\"messagePurpose\":\"" +
                   jsonEscape(purpose) +
                   "\",\"messageType\":\"" + jsonEscape(purpose) +
                   "\"},\"body\":" + bodyJson + "}";
        }

        std::string playerEntityJson() {
            float pos[3]{};
            const bool havePos =
                chatinput::localPlayerPosition(pos);
            char buf[256];
            std::snprintf(
                buf, sizeof(buf),
                "{\"color\":\"ffededed\",\"dimension\":0,"
                "\"id\":-4294967295,\"name\":\"%s\","
                "\"position\":{\"x\":%f,\"y\":%f,\"z\":%f},"
                "\"type\":\"minecraft:player\",\"variant\":0,"
                "\"yRot\":0}",
                jsonEscape(chatinput::localPlayerName().empty()
                               ? std::string("Player")
                               : chatinput::localPlayerName())
                    .c_str(),
                havePos ? pos[0] : 0.0f, havePos ? pos[1] : 0.0f,
                havePos ? pos[2] : 0.0f);
            return buf;
        }

        // MakeCode subscribes PositionCommand at every program
        // start and caches the player position from it
        // (builder origin / player.position()); without it the
        // cache stays (0,0,0) and builder fill/setblock land at
        // absolute y=0.. near the world origin, which the game
        // rejects as outside the loaded world when the player
        // is elsewhere (measured 2026-12-20 16:10). Send the
        // Education entity shape plus flat position fields.
        void sendPositionCommand(bool force) {
            if (!g_positionSubscribed.load()) return;
            const unsigned long long now = GetTickCount64();
            if (!force &&
                now - g_lastPositionSentMs.load() < 500)
                return;
            float pos[3]{};
            if (!chatinput::localPlayerPosition(pos)) return;
            g_lastPositionSentMs.store(now);
            char buf[1024];
            std::snprintf(
                buf, sizeof(buf),
                "{\"eventName\":\"PositionCommand\","
                "\"player\":%s,"
                "\"position\":{\"x\":%f,\"y\":%f,\"z\":%f},"
                "\"x\":%f,\"y\":%f,\"z\":%f,"
                "\"measurements\":null,"
                "\"properties\":{\"x\":%f,\"y\":%f,\"z\":%f}}",
                playerEntityJson().c_str(), pos[0], pos[1],
                pos[2], pos[0], pos[1], pos[2], pos[0], pos[1],
                pos[2]);
            respondFromApp(
                envelopeResponse("", "event", buf,
                                 "PositionCommand"),
                "PositionCommand");
        }

        void respondCommand(const std::string& requestId,
                            int statusCode,
                            const std::string& statusMessage) {
            respondFromApp(
                envelopeResponse(
                    requestId, "commandResponse",
                    "{\"statusCode\":" +
                        std::to_string(statusCode) +
                        ",\"statusMessage\":\"" +
                        jsonEscape(statusMessage) +
                        "\",\"result\":" +
                        (statusCode == 0 ? "true" : "false") +
                        "}"),
                "responseFromApp");
        }

        void respondCommandBody(const std::string& requestId,
                                const std::string& bodyJson) {
            respondFromApp(envelopeResponse(requestId,
                                            "commandResponse",
                                            bodyJson),
                           "responseFromApp");
        }

        // MakeCode's boolean test blocks read body.matches
        // (blocks.testForBlockAsync / testForBlocksAsync in the
        // 2.2.14 runtime), not body.result and not statusCode. A
        // false test is still a successfully executed command, so
        // keep statusCode 0; a -1 would make the editor mark the
        // program as errored just because an IF condition was false.
        void respondQueryResult(const std::string& requestId,
                                bool matched) {
            const char* v = matched ? "true" : "false";
            const std::string body =
                std::string("{\"statusCode\":0,") +
                "\"statusMessage\":\"\",\"result\":" + v +
                ",\"matches\":" + v + "}";
            respondFromApp(envelopeResponse(requestId,
                                            "commandResponse",
                                            body),
                           "responseFromApp");
            log::info("CodeBuilder WebView: query response "
                      "requestId={} matches={}",
                      requestId, matched);
        }

        std::string lowerAscii(std::string v) {
            for (char& c : v)
                c = static_cast<char>(
                    std::tolower(static_cast<unsigned char>(c)));
            return v;
        }

        std::string trimAscii(const std::string& v) {
            std::size_t b = 0, e = v.size();
            while (b < e && std::isspace(
                                static_cast<unsigned char>(v[b])))
                ++b;
            while (e > b && std::isspace(
                                static_cast<unsigned char>(v[e - 1])))
                --e;
            return v.substr(b, e - b);
        }

        // No existing code path reads the local player's name
        // (checked chatinput/player/instance), so the host
        // presents one consistent name: the same string is
        // returned for getlocalplayername and used as the
        // PlayerMessage Sender, which is what the simulator
        // compares. Replace with the real name if a verified
        // getter appears.
        std::string localPlayerName() {
            std::string n = chatinput::localPlayerName();
            return n.empty() ? std::string("Player") : n;
        }

        // ---- structured commandRequest (name + input) ----
        // Real payload measured 2026-12-20 02:25 (retail,
        // simulator start):
        //   {"header":{"requestId":"0","messagePurpose":
        //    "commandRequest",...},"body":{"input":{},
        //    "origin":{"type":"player"},
        //    "name":"geteduclientinfo","version":1,
        //    "overload":"default"}}
        // i.e. the OLD websocket structured form, not the
        // commandLine form. The previous code only looked for
        // "commandLine", so every structured request fell into
        // the empty ack. Agent/world commands arrive the same
        // way (name + input object whose values are the command
        // arguments in order; nested objects such as a position
        // flatten depth-first). The exact input schema per
        // command is not documented (pxt-minecraft is private),
        // so reconstruction is generic value flattening and the
        // raw payload is always logged for the next split.
        bool parseJsonStringAt(const std::string& json,
                               std::size_t& i, std::string& out) {
            // i points at the opening quote. Reuse the field
            // extractor's escape handling by wrapping the token.
            if (i >= json.size() || json[i] != '"') return false;
            std::size_t j = i + 1;
            while (j < json.size()) {
                if (json[j] == '\\') { j += 2; continue; }
                if (json[j] == '"') break;
                ++j;
            }
            if (j >= json.size()) return false;
            const std::string wrapped =
                "{\"k\":" + json.substr(i, j - i + 1) + "}";
            i = j + 1;
            return jsonStringField(wrapped, "k", out);
        }

        void skipJsonWs(const std::string& json, std::size_t& i) {
            while (i < json.size() &&
                   std::isspace(
                       static_cast<unsigned char>(json[i])))
                ++i;
        }

        bool flattenJsonValue(const std::string& json,
                              std::size_t& i,
                              std::vector<std::string>& tokens);

        // A MakeCode position object
        // {x,y,z,xrelative,yrelative,zrelative,local,camera} is ONE
        // command argument triple, not eight scalars: relative axes
        // become ~ / ~<offset>, absolute axes stay numeric, and the
        // local/camera flags are not command-line tokens at all.
        // Flattening it scalar-by-scalar produced the invalid
        // '/setblock 0 0 0 true true true false false ice 0' seen in
        // the 2026-12-20 02:33 log.
        bool flattenPositionValue(const std::string& json,
                                  std::size_t& i,
                                  std::vector<std::string>& tokens) {
            skipJsonWs(json, i);
            if (i >= json.size() || json[i] != '{')
                return flattenJsonValue(json, i, tokens);
            ++i;
            std::string coord[3] = {"0", "0", "0"};
            bool relative[3] = {false, false, false};
            skipJsonWs(json, i);
            if (i < json.size() && json[i] == '}') {
                ++i;
            } else {
                while (true) {
                    skipJsonWs(json, i);
                    std::string key;
                    if (!parseJsonStringAt(json, i, key))
                        return false;
                    skipJsonWs(json, i);
                    if (i >= json.size() || json[i] != ':')
                        return false;
                    ++i;
                    std::vector<std::string> value;
                    if (!flattenJsonValue(json, i, value))
                        return false;
                    const std::string v =
                        value.empty() ? std::string{} : value[0];
                    if (key == "x") coord[0] = v;
                    else if (key == "y") coord[1] = v;
                    else if (key == "z") coord[2] = v;
                    else if (key == "xrelative")
                        relative[0] = v == "true";
                    else if (key == "yrelative")
                        relative[1] = v == "true";
                    else if (key == "zrelative")
                        relative[2] = v == "true";
                    // local / camera: dropped, not CLI tokens.
                    skipJsonWs(json, i);
                    if (i < json.size() && json[i] == ',') {
                        ++i;
                        continue;
                    }
                    if (i < json.size() && json[i] == '}') {
                        ++i;
                        break;
                    }
                    return false;
                }
            }
            for (int axis = 0; axis < 3; ++axis) {
                if (!relative[axis]) {
                    tokens.push_back(coord[axis]);
                } else if (coord[axis] == "0" ||
                           coord[axis] == "0.0" ||
                           coord[axis].empty()) {
                    tokens.push_back("~");
                } else {
                    tokens.push_back("~" + coord[axis]);
                }
            }
            return true;
        }

        // True when the object at i carries position keys at
        // depth 1 (xrelative/...). Position objects do not
        // always sit under a "position" key: fill uses
        // from/to, clone uses begin/end/destination, and
        // flattening those generically leaked the relative
        // flags as command tokens ('/fill 0 0 0 0 0 0 false
        // false false ...', measured 2026-12-20 03:42).
        bool objectIsPosition(const std::string& json,
                              std::size_t i) {
            if (i >= json.size() || json[i] != '{')
                return false;
            int depth = 0;
            while (i < json.size()) {
                const char ch = json[i];
                if (ch == '"') {
                    std::size_t j = i;
                    std::string token;
                    if (!parseJsonStringAt(json, j, token))
                        return false;
                    if (depth == 1) {
                        std::size_t k = j;
                        skipJsonWs(json, k);
                        if (k < json.size() &&
                            json[k] == ':' &&
                            (token == "xrelative" ||
                             token == "yrelative" ||
                             token == "zrelative"))
                            return true;
                    }
                    i = j;
                    continue;
                }
                if (ch == '{' || ch == '[') ++depth;
                else if (ch == '}' || ch == ']') {
                    --depth;
                    if (depth == 0) return false;
                }
                ++i;
            }
            return false;
        }

        // Appends scalar values of a JSON value, depth-first, in
        // document order. Object keys are dropped (argument
        // order is what the command line needs); nulls dropped.
        bool flattenJsonValue(const std::string& json,
                              std::size_t& i,
                              std::vector<std::string>& tokens) {
            skipJsonWs(json, i);
            if (i >= json.size()) return false;
            const char c = json[i];
            if (c == '{' && objectIsPosition(json, i))
                return flattenPositionValue(json, i, tokens);
            if (c == '"') {
                std::string v;
                if (!parseJsonStringAt(json, i, v)) return false;
                if (!v.empty()) tokens.push_back(std::move(v));
                return true;
            }
            if (c == '{') {
                ++i;
                skipJsonWs(json, i);
                if (i < json.size() && json[i] == '}') {
                    ++i;
                    return true;
                }
                while (true) {
                    skipJsonWs(json, i);
                    std::string key;
                    if (!parseJsonStringAt(json, i, key))
                        return false;
                    skipJsonWs(json, i);
                    if (i >= json.size() || json[i] != ':')
                        return false;
                    ++i;
                    const bool valueOk =
                        (key == "position" || key == "from" ||
                         key == "to" || key == "begin" ||
                         key == "end" ||
                         key == "destination")
                            ? flattenPositionValue(json, i, tokens)
                            : flattenJsonValue(json, i, tokens);
                    if (!valueOk) return false;
                    skipJsonWs(json, i);
                    if (i < json.size() && json[i] == ',') {
                        ++i;
                        continue;
                    }
                    if (i < json.size() && json[i] == '}') {
                        ++i;
                        return true;
                    }
                    return false;
                }
            }
            if (c == '[') {
                ++i;
                skipJsonWs(json, i);
                if (i < json.size() && json[i] == ']') {
                    ++i;
                    return true;
                }
                while (true) {
                    if (!flattenJsonValue(json, i, tokens))
                        return false;
                    skipJsonWs(json, i);
                    if (i < json.size() && json[i] == ',') {
                        ++i;
                        continue;
                    }
                    if (i < json.size() && json[i] == ']') {
                        ++i;
                        return true;
                    }
                    return false;
                }
            }
            // number / true / false / null literal
            const std::size_t start = i;
            while (i < json.size() &&
                   (std::isalnum(
                        static_cast<unsigned char>(json[i])) ||
                    json[i] == '-' || json[i] == '+' ||
                    json[i] == '.'))
                ++i;
            if (i == start) return false;
            const std::string lit =
                json.substr(start, i - start);
            if (lit != "null") tokens.push_back(lit);
            return true;
        }

        // MakeCode sends the OLD websocket/Education command
        // names (createagent, place, move, ...). Retail has no
        // such top-level commands: agent operations are
        // subcommands of /agent, and /place is an unrelated
        // vanilla command. Measured 2026-12-20 02:49: the
        // TextPacket path sent '/createagent' and
        // '/place 1 left' verbatim, so the agent never reacted
        // even though IPC and packet sending both succeeded.
        // Translate structured agent names to the retail
        // /agent form; the original name stays in nameOut so
        // logs show both sides of the translation.
        std::string translateAgentCommandHead(
            const std::string& lowerName, bool structured) {
            if (lowerName == "createagent") return "agent create";
            if (lowerName == "tpagent") return "agent tp";
            if (!structured) return {};
            static constexpr const char* kAgentSubcommands[] = {
                "move", "turn", "attack", "destroy", "drop",
                "dropall", "inspect", "inspectdata", "detect",
                "detectredstone", "transfer", "collect", "till",
                "place", "setitem", "getitemcount",
                "getitemspace", "getitemdetail", "getposition",
                "interact",
            };
            for (const char* sub : kAgentSubcommands) {
                if (lowerName == sub)
                    return std::string("agent ") + sub;
            }
            return {};
        }

        bool isIntegerToken(const std::string& t) {
            if (t.empty()) return false;
            std::size_t k = (t[0] == '-' || t[0] == '+') ? 1 : 0;
            if (k >= t.size()) return false;
            for (; k < t.size(); ++k)
                if (!std::isdigit(
                        static_cast<unsigned char>(t[k])))
                    return false;
            return true;
        }

        // MakeCode's command layer still emits the legacy
        // tileData integer (setblock/fill/clone input carries
        // tileData, and the generated commandLine keeps it),
        // but retail removed that argument in 1.19.70 in
        // favour of block states: '/setblock ~ ~ ~ ice 0' is
        // a syntax error at the 0 (measured 2026-12-20
        // 03:42, ice and air). Drop the integer where the
        // legacy grammar put it. A non-zero value encoded a
        // block variant that has no generic state mapping,
        // so it is logged and the default state is placed.
        std::string stripLegacyTileData(
            const std::string& lowerName,
            const std::string& line) {
            if (lowerName != "setblock" &&
                lowerName != "fill" && lowerName != "clone" &&
                lowerName != "testforblock")
                return line;
            std::vector<std::string> tok;
            std::size_t start = 0;
            while (start < line.size()) {
                const std::size_t sp = line.find(' ', start);
                if (sp == std::string::npos) {
                    tok.push_back(line.substr(start));
                    break;
                }
                if (sp > start)
                    tok.push_back(line.substr(start, sp - start));
                start = sp + 1;
            }
            auto dropAt = [&](std::size_t idx) {
                if (idx < tok.size() &&
                    isIntegerToken(tok[idx])) {
                    if (tok[idx] != "0")
                        log::warn(
                            "CodeBuilder WebView: {} の旧"
                            "tileData={} は現行構文に無いため"
                            "落とします line='/{}'",
                            lowerName, tok[idx], line);
                    tok.erase(tok.begin() +
                              static_cast<std::ptrdiff_t>(idx));
                }
            };
            if (lowerName == "setblock" ||
                lowerName == "testforblock") {
                // setblock/testforblock x y z tile [data]
                dropAt(5);
            } else if (lowerName == "fill") {
                // fill x y z x y z tile [data] [mode]
                //      [replaceTile] [replaceData]
                dropAt(8);
                // After the first drop, a trailing integer
                // can only be replaceDataValue.
                if (tok.size() > 10)
                    dropAt(tok.size() - 1);
            } else {
                // clone x y z x y z x y z [mask] [mode]
                //       [tile] [data]
                if (tok.size() > 13)
                    dropAt(tok.size() - 1);
            }
            std::string out;
            for (const auto& t : tok) {
                if (!out.empty()) out += ' ';
                out += t;
            }
            return out;
        }

        // Builds "name arg arg..." (no leading slash) from a
        // commandRequest payload. Accepts both the structured
        // name+input form and a commandLine string anywhere in
        // the payload (body or input). False = unparseable;
        // caller logs the raw payload and answers -1.
        bool buildCommandLine(const std::string& payload,
                              std::string& lineOut,
                              std::string& nameOut) {
            std::string commandLine;
            if (jsonStringField(payload, "commandLine",
                                commandLine) &&
                !trimAscii(commandLine).empty()) {
                lineOut = trimAscii(commandLine);
                if (!lineOut.empty() && lineOut.front() == '/')
                    lineOut.erase(lineOut.begin());
                nameOut = lowerAscii(
                    lineOut.substr(0, lineOut.find(' ')));
                if (nameOut.empty()) return false;
                // Only unambiguous legacy names are translated
                // in commandLine form; an explicit vanilla
                // '/place ...' must stay as written.
                const std::string head =
                    translateAgentCommandHead(nameOut, false);
                if (!head.empty()) {
                    const std::size_t sp = lineOut.find(' ');
                    lineOut = head +
                        (sp == std::string::npos
                             ? std::string{}
                             : lineOut.substr(sp));
                }
                lineOut =
                    stripLegacyTileData(nameOut, lineOut);
                return true;
            }
            std::string name;
            // Body order is input, origin, name, version,
            // overload (measured); input itself may contain
            // "origin" and "name" keys (execute/asOther has
            // input.origin.rules[0].name == "name", which the
            // old first-"origin" search mistook for the
            // command name, 2026-12-20 13:51). The body
            // origin is the one shaped {"type":...}, so
            // anchor on that exact shape.
            std::size_t originPos =
                payload.find("\"origin\":{\"type\"");
            if (originPos == std::string::npos)
                originPos = payload.rfind("\"origin\"");
            if (!jsonStringField(
                    payload, "name", name,
                    originPos == std::string::npos ? 0
                                                   : originPos) &&
                !jsonStringField(payload, "name", name))
                return false;
            name = trimAscii(name);
            if (!name.empty() && name.front() == '/')
                name.erase(name.begin());
            for (char c : name) {
                if (!std::isalnum(
                        static_cast<unsigned char>(c)) &&
                    c != '_' && c != '-' && c != ':')
                    return false;
            }
            if (name.empty()) return false;
            nameOut = lowerAscii(name);
            // execute/asOther (player.say / player.tell):
            // input is {origin:{selector,rules:[{name,
            // value}]}, position, command}. Education runs
            // the inner command as the selected player; our
            // origin is already the local player, so forward
            // the inner command directly instead of
            // flattening the selector into garbage tokens.
            // This is player execution by design, same as
            // Education: agent.* blocks arrive as
            // createagent/move/place/... and are translated
            // to /agent ... below, while blocks.*/player.*
            // arrive with origin.type=player (measured
            // 2026-12-20 13:49: setblock/fill/summon).
            if (nameOut == "execute") {
                std::string inner;
                if (!jsonStringField(payload, "command",
                                     inner))
                    return false;
                inner = trimAscii(inner);
                if (!inner.empty() && inner.front() == '/')
                    inner.erase(inner.begin());
                if (inner.empty()) return false;
                // Preserve the asOther selector: dropping it
                // made agent.say/tell execute as the player
                // (2026-12-20 16:11). rules[0] is
                // {name:"name",value:"<player>[.Agent]"}.
                std::string selectorName;
                const std::size_t rulesPos =
                    payload.find("\"rules\"");
                if (rulesPos != std::string::npos)
                    jsonStringField(payload, "value",
                                    selectorName, rulesPos);
                selectorName = trimAscii(selectorName);
                if (selectorName.empty()) {
                    lineOut = inner;
                    return true;
                }
                std::string quoted;
                for (char c : selectorName) {
                    if (c == '"' || c == '\\') quoted += '\\';
                    quoted += c;
                }
                // "<player>.Agent" is the agent nameTag, but
                // @e[name=...] does not reliably resolve it
                // (websocket reports the same failure); @c is
                // the dedicated own-agent selector (selector
                // type 5 -> kind 4, both editions).
                const bool isAgent =
                    selectorName.size() > 6 &&
                    selectorName.compare(
                        selectorName.size() - 6, 6,
                        ".Agent") == 0;
                lineOut = isAgent
                    ? "execute as @c at @s run " + inner
                    : "execute as @e[name=\"" + quoted +
                          "\"] at @s run " + inner;
                return true;
            }
            std::vector<std::string> tokens;
            // Locate "input" value and flatten it. A string
            // input is taken verbatim as the argument tail.
            std::string inputString;
            const std::string needle = "\"input\"";
            std::size_t pos = payload.find(needle);
            if (pos != std::string::npos) {
                std::size_t i = pos + needle.size();
                skipJsonWs(payload, i);
                if (i < payload.size() && payload[i] == ':') {
                    ++i;
                    skipJsonWs(payload, i);
                    if (i < payload.size() && payload[i] == '"') {
                        if (parseJsonStringAt(payload, i,
                                              inputString) &&
                            !trimAscii(inputString).empty())
                            tokens.push_back(
                                trimAscii(inputString));
                    } else if (!flattenJsonValue(payload, i,
                                                 tokens)) {
                        return false;
                    }
                }
            }
            const std::string head =
                translateAgentCommandHead(nameOut, true);
            lineOut = head.empty() ? name : head;
            for (auto& t : tokens) {
                // Structured selector enum values flatten to
                // names retail does not accept as arguments
                // (measured: /gamemode survival nearestPlayer).
                if (t == "nearestPlayer") t = "@p";
                else if (t == "allPlayers") t = "@a";
                else if (t == "randomPlayer") t = "@r";
                else if (t == "allEntities") t = "@e";
                else if (t == "initiator") t = "@initiator";
            }
            for (const auto& t : tokens) {
                lineOut += ' ';
                lineOut += t;
            }
            lineOut = stripLegacyTileData(nameOut, lineOut);
            return true;
        }

        // Commands the host answers itself instead of forwarding
        // to chat: geteduclientinfo / getlocalplayername are
        // client-side websocket queries (not retail chat
        // commands; Education answers them in-process), and
        // closechat only exists in Education. Field names from
        // the documented websocket response shapes (mcwss
        // EduClientInfo / LocalPlayerName structs).
        bool answerLocalCommand(const std::string& name,
                                const std::string& requestId) {
            if (name == "geteduclientinfo") {
                // Answer with protocol 2.X. With header.version 1
                // the runtime takes its legacy 1.1 path, where it
                // (a) rejects agent commands as "not available in
                // this version", (b) expects body.properties.Result
                // on agent results, and (c) prints its own error
                // command. The 2.X path sends commandLine requests
                // plus action:agent for agent blocks.
                const std::string body =
                    "{\"isEdu\":true,"
                    "\"companionProtocolVersion\":4,"
                    "\"isHost\":true,\"permission\":2,"
                    "\"playersessionuuid\":\"00000000-0000-"
                    "0000-0000-000000000000\","
                    "\"clientuuid\":\"00000000-0000-0000-"
                    "0000-000000000000\","
                    "\"statusCode\":0,\"statusMessage\":\"\"}";
                respondFromApp(
                    envelopeResponse(requestId,
                                     "commandResponse", body, "",
                                     kMakeCodeHostProtocolVersion),
                    "responseFromApp");
                log::info("CodeBuilder WebView: "
                          "geteduclientinfo -> MakeCode protocol "
                          "2.X (header.version={})",
                          kMakeCodeHostProtocolVersion);
                return true;
            }
            // "name" is not a slash command in either
            // edition (no commands.name.* keys in the
            // Education or retail exe). The 2026-12-20
            // 03:42 '不明なコマンド: name' turned out to be
            // our own misparse of execute/asOther (see
            // buildCommandLine), not a MakeCode command;
            // keep answering a genuine name query like
            // getlocalplayername just in case.
            if (name == "getlocalplayername" ||
                name == "name") {
                respondCommandBody(
                    requestId,
                    std::string("{\"localplayername\":\"") +
                        jsonEscape(localPlayerName()) +
                        "\",\"statusCode\":0,"
                        "\"statusMessage\":\"" +
                        jsonEscape(localPlayerName()) + "\"}");
                return true;
            }
            if (name == "getposition") {
                float pos[3]{};
                const bool havePos =
                    chatinput::localPlayerPosition(pos);
                char buf[256];
                std::snprintf(
                    buf, sizeof(buf),
                    "{\"position\":{\"x\":%f,\"y\":%f,"
                    "\"z\":%f},\"x\":%f,\"y\":%f,\"z\":%f,"
                    "\"result\":true,\"statusCode\":%d,"
                    "\"statusMessage\":\"\"}",
                    havePos ? pos[0] : 0.0f,
                    havePos ? pos[1] : 0.0f,
                    havePos ? pos[2] : 0.0f,
                    havePos ? pos[0] : 0.0f,
                    havePos ? pos[1] : 0.0f,
                    havePos ? pos[2] : 0.0f,
                    havePos ? 0 : -1);
                respondCommandBody(requestId, buf);
                return true;
            }
            if (name == "closechat") {
                respondCommand(requestId, 0, "Chat closed");
                return true;
            }
            return false;
        }

        void setSubscription(const std::string& eventName,
                             bool subscribed) {
            const std::string key = lowerAscii(eventName);
            {
                std::scoped_lock lock(g_subMutex);
                auto& v = g_subscriptions;
                v.erase(std::remove(v.begin(), v.end(), key),
                        v.end());
                if (subscribed) v.push_back(key);
            }
            if (key == "playermessage")
                g_playerMessageSubscribed.store(subscribed);
            if (key == "blockplaced")
                g_blockPlacedSubscribed.store(subscribed);
            if (key == "positioncommand") {
                g_positionSubscribed.store(subscribed);
                if (subscribed) sendPositionCommand(true);
            }
            log::info("CodeBuilder WebView: IPC {} event={} "
                      "(PlayerMessage購読={})",
                      subscribed ? "subscribe" : "unsubscribe",
                      eventName,
                      g_playerMessageSubscribed.load());
        }

        void clearSubscriptions(const char* why) {
            {
                std::scoped_lock lock(g_subMutex);
                g_subscriptions.clear();
            }
            if ((g_playerMessageSubscribed.exchange(false) |
                 g_blockPlacedSubscribed.exchange(false) |
                 g_positionSubscribed.exchange(false)))
                log::info("CodeBuilder WebView: 購読を解除しま"
                          "した ({})",
                          why);
        }

        void drainPlacedEvents() {
            std::vector<PlacedEvent> ev;
            {
                std::scoped_lock lock(g_placedMutex);
                ev.swap(g_placedQueue);
            }
            for (const auto& e : ev) {
                if (!g_blockPlacedSubscribed.load()) continue;
                std::string ns = "minecraft", id = e.id;
                if (auto pos = e.id.find(':'); pos != std::string::npos) {
                    ns = e.id.substr(0, pos);
                    id = e.id.substr(pos + 1);
                }
                const std::string body =
                    "{\"eventName\":\"BlockPlaced\","
                    "\"player\":" +
                    playerEntityJson() + ","
                    "\"block\":{\"namespace\":\"" +
                    jsonEscape(ns) + "\",\"id\":\"" +
                    jsonEscape(id) + "\",\"aux\":" +
                    std::to_string(e.aux) +
                    "},\"tool\":{\"namespace\":\"" +
                    jsonEscape(ns) + "\",\"id\":\"" +
                    jsonEscape(id) + "\",\"aux\":" +
                    std::to_string(e.aux) +
                    ",\"stackSize\":1},"
                    "\"placementMethod\":0,"
                    "\"placedUnderWater\":false,"
                    "\"placedUnderwater\":false,\"count\":1,"
                    "\"measurements\":null,"
                    "\"properties\":{\"Block\":\"" +
                    jsonEscape(e.id) +
                    "\",\"Aux\":" + std::to_string(e.aux) +
                    ",\"PlacementMethod\":0,"
                    "\"PlacedUnderWater\":false,"
                    "\"Player\":" + playerEntityJson() +
                    ",\"Tool\":{\"namespace\":\"" +
                    jsonEscape(ns) + "\",\"id\":\"" +
                    jsonEscape(id) + "\",\"aux\":" +
                    std::to_string(e.aux) +
                    ",\"stackSize\":1}}}";
                log::info("CodeBuilder WebView: BlockPlaced転送 {} aux={}",
                          e.id, e.aux);
                respondFromApp(
                    envelopeResponse("", "event", body,
                                     "BlockPlaced"),
                    "BlockPlaced");
            }
        }

        // Player typed a chat line in game (chatinput detour).
        // Education forwards it to the simulator as a
        // PlayerMessage event; that is what starts an
        // onChatCommand program ("run" etc.). Slash commands do
        // not produce PlayerMessage in Education (and our own
        // forwarded command lines never reach this listener:
        // sendLine bypasses the detour), so no self-loop.
        void onUserChatLine(const std::string& rawText) {
            const std::string text = trimAscii(rawText);
            if (text.empty()) return;
            if (text.front() == '/') {
                log::info("CodeBuilder WebView: PlayerMessage"
                          "対象外 (slash command) '{}'",
                          text);
                return;
            }
            if (!g_playerMessageSubscribed.load()) {
                log::info("CodeBuilder WebView: PlayerMessage"
                          "未subscribeのため転送しません '{}' "
                          "(シミュレータ開始後にチャットで"
                          "コマンド名を打ってください)",
                          text);
                return;
            }
            const std::string sender = localPlayerName();
            const std::string body =
                "{\"eventName\":\"PlayerMessage\","
                "\"sender\":\"" +
                jsonEscape(sender) +
                "\",\"receiver\":\"\",\"message\":\"" +
                jsonEscape(text) +
                "\",\"type\":\"chat\",\"measurements\":null,"
                "\"properties\":{\"Message\":\"" +
                jsonEscape(text) +
                "\",\"Sender\":\"" + jsonEscape(sender) +
                "\",\"Receiver\":\"\","
                "\"MessageType\":\"chat\"}}";
            log::info("CodeBuilder WebView: PlayerMessage転送 "
                      "'{}' sender={}",
                      text, sender);
            // Event name as the emit argument, like the real
            // host (CodeBuilderReset / PlayerMessage in the
            // Education chrome_debug.log); command responses
            // use "responseFromApp".
            respondFromApp(
                envelopeResponse("", "event", body,
                                 "PlayerMessage"),
                "PlayerMessage");
        }

        // --------------------------------------- handler objects
        // One heap object per handler kind, refcounted, with the
        // exact IID the runtime may QueryInterface for (plus
        // IUnknown). Anything else is E_NOINTERFACE, so the
        // runtime can never call through a slot we do not have.
        struct Handler {
            void**            vtbl;
            std::atomic<long> refs{1};
            const GUID*       iid;
        };

        HRESULT STDMETHODCALLTYPE handlerQueryInterface(
            void* self, const GUID* riid, void** out) {
            if (!out) return E_POINTER;
            *out = nullptr;
            if (!riid) return E_POINTER;
            static constexpr GUID kUnknown = {
                0x00000000, 0x0000, 0x0000,
                {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
            auto* h = static_cast<Handler*>(self);
            if (std::memcmp(riid, &kUnknown, sizeof(GUID)) == 0 ||
                (h->iid &&
                 std::memcmp(riid, h->iid, sizeof(GUID)) == 0)) {
                *out = self;
                h->refs.fetch_add(1);
                return S_OK;
            }
            return E_NOINTERFACE;
        }

        ULONG STDMETHODCALLTYPE handlerAddRef(void* self) {
            return static_cast<ULONG>(
                static_cast<Handler*>(self)->refs.fetch_add(1) + 1);
        }

        ULONG STDMETHODCALLTYPE handlerRelease(void* self) {
            auto* h = static_cast<Handler*>(self);
            const long n = h->refs.fetch_sub(1) - 1;
            if (n == 0) delete h;
            return static_cast<ULONG>(n < 0 ? 0 : n);
        }

        // Handler IIDs from the WebView2 IDL.
        constexpr GUID kIidEnvHandler = {
            0x4e8a3389, 0xc9d8, 0x4bd2,
            {0xb6, 0xb5, 0x12, 0x4f, 0xee, 0x6c, 0xc1, 0x4d}};
        constexpr GUID kIidControllerHandler = {
            0x6c4819f3, 0xc9b7, 0x4260,
            {0x81, 0x27, 0xc9, 0xf5, 0xbd, 0xe7, 0xf6, 0x8c}};
        constexpr GUID kIidWebMessageHandler = {
            0x57213f19, 0x00e6, 0x49fa,
            {0x8e, 0x07, 0x89, 0x8e, 0xa0, 0x1e, 0xcb, 0xd2}};
        constexpr GUID kIidNavCompletedHandler = {
            0xd33a35bf, 0x1c49, 0x4f98,
            {0x93, 0xab, 0x00, 0x6e, 0x05, 0x33, 0xfe, 0x1c}};
        constexpr GUID kIidProcessFailedHandler = {
            0x79e0aea4, 0x990b, 0x42d9,
            {0xaa, 0x1d, 0x0f, 0xcc, 0x2e, 0x5b, 0xc7, 0xbf}};
        constexpr GUID kIidAccelHandler = {
            0xb29c7e28, 0xfa79, 0x41a8,
            {0x8e, 0x44, 0x65, 0x81, 0x1c, 0x76, 0xdc, 0xb2}};
        constexpr GUID kIidAddScriptHandler = {
            0xb99369f3, 0x9b11, 0x47b5,
            {0xbc, 0x6f, 0x8e, 0x78, 0x95, 0xfc, 0xea, 0x17}};
        constexpr GUID kIidExecScriptHandler = {
            0x49511172, 0xcc67, 0x4bca,
            {0x99, 0x23, 0x13, 0x71, 0x12, 0xf4, 0xc4, 0xcc}};

        Handler* makeHandler(void* invoke, const GUID* iid) {
            auto* h = new Handler();
            auto** vt = new void*[4];
            vt[0] = reinterpret_cast<void*>(&handlerQueryInterface);
            vt[1] = reinterpret_cast<void*>(&handlerAddRef);
            vt[2] = reinterpret_cast<void*>(&handlerRelease);
            vt[3] = invoke;
            h->vtbl = vt;
            h->iid = iid;
            return h;
        }
        // Note: vtables are intentionally leaked (4 pointers per
        // handler, a handful per session) rather than risking a
        // free while the runtime still holds the handler.

        // --------------------------------------------- game window
        // Same rule as education.cpp gameWindow(): the largest
        // visible top-level window of this process. (The UWP
        // host window belongs to ApplicationFrameHost; our own
        // window is the one we can own/overlay reliably, and it
        // is what the overlay precedent uses.)
        HWND findGameWindow() {
            struct Ctx {
                DWORD pid;
                HWND  best;
                LONG  area;
            } ctx{GetCurrentProcessId(), nullptr, 0};
            EnumWindows(
                [](HWND hwnd, LPARAM lp) -> BOOL {
                    auto* c = reinterpret_cast<Ctx*>(lp);
                    if (hwnd == g_hwnd) return TRUE;
                    DWORD pid = 0;
                    GetWindowThreadProcessId(hwnd, &pid);
                    if (pid != c->pid || !IsWindowVisible(hwnd))
                        return TRUE;
                    RECT rc{};
                    if (!GetClientRect(hwnd, &rc)) return TRUE;
                    const LONG area =
                        (rc.right - rc.left) * (rc.bottom - rc.top);
                    if (area > c->area) {
                        c->area = area;
                        c->best = hwnd;
                    }
                    return TRUE;
                },
                reinterpret_cast<LPARAM>(&ctx));
            return ctx.best;
        }

        // Client rect of the game window in screen coordinates.
        bool gameClientRect(RECT& out) {
            HWND game = findGameWindow();
            if (!game) return false;
            RECT rc{};
            if (!GetClientRect(game, &rc)) return false;
            POINT tl{rc.left, rc.top};
            POINT br{rc.right, rc.bottom};
            if (!ClientToScreen(game, &tl) ||
                !ClientToScreen(game, &br))
                return false;
            out = {tl.x, tl.y, br.x, br.y};
            return out.right > out.left && out.bottom > out.top;
        }

        // code_screen.json geometry: the webview control
        // fills the content panel, whose width depends on
        // the code_screen_view option (0=split_right,
        // 1=full_right, 2=split_left, 3=full_left; pads of
        // 50%/10% on one side). Retail does not register
        // that option (education gate), so the byte the
        // bindings read is 0 = split_right: right half.
        // The +/-16px JsonUI insets cancel out, so no GUI
        // scale conversion is needed.
        std::atomic<int> g_viewMode{0};

        RECT webViewRect(const RECT& rc) {
            static constexpr double kLeft[4] = {0.5, 0.1, 0.0, 0.0};
            static constexpr double kWidth[4] = {0.5, 0.9, 0.5, 0.9};
            const int v = std::clamp(g_viewMode.load(), 0, 3);
            const LONG w = rc.right - rc.left;
            const LONG left =
                rc.left + std::lround(w * kLeft[v]);
            return {left, rc.top,
                    left + std::lround(w * kWidth[v]), rc.bottom};
        }

        // ------------------------------------------ loader search
        std::wstring exeDir() {
            wchar_t path[MAX_PATH]{};
            const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
            if (!n) return {};
            std::wstring p(path, n);
            const auto slash = p.find_last_of(L"\\/");
            return slash == std::wstring::npos
                       ? std::wstring{}
                       : p.substr(0, slash);
        }

        bool fileExists(const std::wstring& p) {
            const DWORD a = GetFileAttributesW(p.c_str());
            return a != INVALID_FILE_ATTRIBUTES &&
                   !(a & FILE_ATTRIBUTE_DIRECTORY);
        }

        // WebView2Loader.dll: next to the exe first (LeviLauncher
        // instances may or may not carry it), then the installed
        // UWP package (any MinecraftUWP version), then the plain
        // DLL search path. Loading by full path only, except the
        // last resort which relies on the standard search order.
        HMODULE loadLoader(std::wstring& usedPath) {
            std::vector<std::wstring> candidates;
            const std::wstring dir = exeDir();
            if (!dir.empty())
                candidates.push_back(dir + L"\\WebView2Loader.dll");
            wchar_t prog[MAX_PATH]{};
            if (GetEnvironmentVariableW(L"ProgramFiles", prog,
                                        MAX_PATH)) {
                const std::wstring base =
                    std::wstring(prog) + L"\\WindowsApps\\";
                WIN32_FIND_DATAW fd{};
                HANDLE h = FindFirstFileW(
                    (base + L"Microsoft.MinecraftUWP_*").c_str(), &fd);
                if (h != INVALID_HANDLE_VALUE) {
                    do {
                        if (fd.dwFileAttributes &
                            FILE_ATTRIBUTE_DIRECTORY)
                            candidates.push_back(
                                base + fd.cFileName +
                                L"\\WebView2Loader.dll");
                    } while (FindNextFileW(h, &fd));
                    FindClose(h);
                }
            }
            for (const auto& c : candidates) {
                if (!fileExists(c)) continue;
                if (HMODULE m = LoadLibraryW(c.c_str())) {
                    usedPath = c;
                    return m;
                }
                log::warn("CodeBuilder WebView: loader {} を"
                          "読み込めませんでした ({})",
                          narrow(c.c_str()), GetLastError());
            }
            if (HMODULE m = LoadLibraryW(L"WebView2Loader.dll")) {
                usedPath = L"WebView2Loader.dll (search path)";
                return m;
            }
            return nullptr;
        }

        // Writable user-data folder under %LOCALAPPDATA%\MoonlitNBT,
        // CodeBuilderWebView2 subfolder, falling back to %TEMP%. The exe
        // folder (WindowsApps / LeviLauncher) is not assumed
        // writable.
        std::wstring userDataFolder() {
            wchar_t buf[MAX_PATH]{};
            std::wstring base;
            if (GetEnvironmentVariableW(L"LOCALAPPDATA", buf,
                                        MAX_PATH))
                base = std::wstring(buf) + L"\\MoonlitNBT";
            else if (GetTempPathW(MAX_PATH, buf))
                base = std::wstring(buf) + L"MoonlitNBT";
            if (base.empty()) return {};
            CreateDirectoryW(base.c_str(), nullptr);
            std::wstring folder = base + L"\\CodeBuilderWebView2";
            CreateDirectoryW(folder.c_str(), nullptr);
            return folder;
        }

        // ------------------------------------------------- bridge
        // The real Education host injects an IPC setup script
        // into the page before it loads (extracted from the
        // Education exe, file offset 0xcc93690, 8758 bytes):
        // HostInterface with a CEF-native postMessage, plus
        // Observable/IpcRenderer (sendToHost/on/
        // responseFromApp), IpcCodeScreenRenderer
        // (dismiss/contentLoaded), telemetry/worldStorage/
        // lesson/python, and loadIpc.setup* entry points the
        // game delegate calls on load. Retail keeps only the
        // call sites (loadIpc.setupCodeScreen() etc.), not
        // the script. Our earlier hand-rolled ipcRenderer
        // lacked sendToHost/on/emit, so MakeCode could not
        // handshake and reloaded after ~6s (#reload) with no
        // IPC reaching us. Below is that script verbatim
        // except the CEF `native function postMessage();`
        // line, replaced with a chrome.webview.postMessage
        // forwarder, plus document-created setup calls so
        // setupCodeScreen's DOMContentLoaded listener fires.
        const wchar_t* bridgeScript() {
            return LR"MOONLITIPC(
const HostCommand = Object.freeze({
	Command: "command",
	CodeScreen: "codeScreen",
	WorldStorage: "worldStorage",
	Telemetry: "telemetry",
	Python: "python",
	LessonProgression: "lesson.Progression",
	Reset: "CodeBuilderReset"
});

function HostInterface() {

	this._sendToHost = (hostCommand, methodName, payload = undefined) => {
		const postMessage = (hostCommand, methodName, payload) => { try { window.chrome.webview.postMessage({ hostCommand: String(hostCommand), methodName: String(methodName), payload: (payload === undefined ? null : String(payload)) }); } catch (e) { console.error('moonlit postMessage', e); } };
		if (payload) {
			postMessage(hostCommand, methodName, payload);
		} else {
			postMessage(hostCommand, methodName);
		}
	}

	this.sendToHost = (data) => {
		this._sendToHost(HostCommand.Command, 'sendToHost', JSON.stringify(data));
	}

	this.dismiss = () => {
		this._sendToHost(HostCommand.CodeScreen, 'dismiss');
	};

	this.codeScreenContentLoaded = () => {
		this._sendToHost(HostCommand.CodeScreen, 'contentLoaded');
	};

	/** @type {(value: boolean) => void} */
	this.setIsResetImplemented = (value) => {
		this._sendToHost(HostCommand.CodeScreen, 'isResetImplemented', JSON.stringify({ 'data': value }));
	}

	this.worldStorageInstantiate = () => {
		this._sendToHost(HostCommand.WorldStorage, 'instantiate');
	};

	this.worldStorageSetCodeStatus = (codeStatus) => {
		this._sendToHost(HostCommand.WorldStorage, 'setCodeStatus', JSON.stringify({ 'data': codeStatus }));
	};

	this.telemetryLog = (message) => {
		this._sendToHost(HostCommand.Telemetry, 'log', JSON.stringify({ 'data': message }));
	};

	this.telemetryError = (message) => {
		this._sendToHost(HostCommand.Telemetry, 'error', JSON.stringify({ 'data': message }));
	};

	this.telemetryWarn = (message) => {
		this._sendToHost(HostCommand.Telemetry, 'warn', JSON.stringify({ 'data': message }));
	};

	this.telemetryRegister = (data) => {
		this._sendToHost(HostCommand.Telemetry, 'register', JSON.stringify({ 'data': data }));
	};

	this.telemetrySetUrl = (url) => {
		this._sendToHost(HostCommand.Telemetry, 'setUrl', JSON.stringify({ 'data': url }));
	};

	this.telemetrySetName = (name) => {
		this._sendToHost(HostCommand.Telemetry, 'setName', JSON.stringify({ 'data': name }));
	};

	this.telemetrySetContext = (context) => {
		this._sendToHost(HostCommand.Telemetry, 'setContext', JSON.stringify({ 'data': context }));
	};

	this.pythonInitialize = () => {
		this._sendToHost(HostCommand.Python, 'initialize');
	};

	this.pythonExecute = (pyScript) => {
		this._sendToHost(HostCommand.Python, 'execute', JSON.stringify({ 'data': pyScript }))
	};

	this.pythonCancel = () => {
		this._sendToHost(HostCommand.Python, 'cancel');
	};

	this.pythonCompile = (pyScript) => {
		this._sendToHost(HostCommand.Python, 'compile', JSON.stringify({ 'data': pyScript }));
	};

	this.lessonProgressionCompleted = () => {
		this._sendToHost(HostCommand.LessonProgression, 'completed');
	};

	this.lessonProgressionGetState = () => {
		this._sendToHost(HostCommand.LessonProgression, 'getState');
	};
}

/*********Begin Extension Hooks***********/

function Observable() {
	this.events = new Array();

	this.on = function (event, listener) {
		this.events[event] = this.events[event] || new Array();
		this.events[event].push(listener);
	}

	this.removeListener = function (event, listener) {
		if (this.events[event]) {
			const idx = this.events[event].indexOf(listener);
			if (idx > -1) {
				this.events[event].splice(idx, 1);
			}
		}
	}

	this.emit = function (event) {
		if (this.events[event]) {
			const listeners = this.events[event].slice();
			for (let listener of listeners) {
				listener.apply(this, arguments);
			}
		}
	}

	let id = 0;
	// Original responseFromApp signature was function(message). Try to keep it the same
	// to avoid breaking backward compatability, in case an ide overrided it.
	this.responseFromApp = function (message, eventName) {
		eventName = eventName || 'responseFromApp';

		let index = id++;
		try {
			let testJson = JSON.parse(message);
			// When reporting try to use the name of the event
			// provided by the header, otherwise fallback
			// to the one provided in the function call.
			let name = testJson?.header?.eventName || testJson?.body?.eventName || eventName;
			console.info(`self.responseFromApp(message, "${name}") (${index})`, testJson);
		} catch (e) {
			console.warn(`self.responseFromApp(error, "${eventName}") (${index})`, e);
		}

		this.emit(eventName, message);
	}


	this.once = function (event, listener) {
		this.on(event, function g() {
			this.removeListener(event, g);
			listener.apply(self, arguments);
		});
	}
}

function VisibilityObservable() {
	this.onShow = function () {
		this.emit('onShow');
	}

	this.onHide = function () {
		this.emit('onHide');
	}
}
VisibilityObservable.prototype = new Observable;

function IpcRenderer() {
	this.sendToHost = function (eventName, data) {
		hostInterface.sendToHost(data);
	};

	/** @type {(callback: (...Args) => void) => void } */
	this.registerResetCallback = function (callback) {
		this.on(HostCommand.Reset, callback);
		hostInterface.setIsResetImplemented(true);
	}

	/** @type {(callback: (...Args) => void) => void } */
	this.unregisterResetCallback = function (callback) {
		this.removeListener(HostCommand.Reset, callback);
		hostInterface.setIsResetImplemented(false);
	}
}
IpcRenderer.prototype = new Observable;

function IpcCodeScreenRenderer() {
	this.dismiss = function () {
		hostInterface.dismiss();
	};

	this.contentLoaded = function () {
		hostInterface.codeScreenContentLoaded();
	}
}
IpcCodeScreenRenderer.prototype = new VisibilityObservable;

function IpcLesson() {
	function IpcLessonProgression() {
		this.completed = function () {
			hostInterface.lessonProgressionCompleted();
		}

		this.getState = function () {
			hostInterface.lessonProgressionGetState();
		}
	}

	this.Progession = new IpcLessonProgression();
}
IpcLesson.prototype = new Observable;

function IpcWorldStorageApi() {
	this.instantiate = function () {
		hostInterface.worldStorageInstantiate();
	}

	this.setCodeStatus = function (codeStatus) {
		hostInterface.worldStorageSetCodeStatus(codeStatus);
	}
}
IpcWorldStorageApi.prototype = new Observable;

function IpcTelemetry() {
	this.log = function (message) {
		hostInterface.telemetryLog(message);
	};

	this.error = function (message) {
		hostInterface.telemetryError(message);
	};

	this.warn = function (message) {
		hostInterface.telemetryWarn(message);
	};

	this.register = function (name, url, context) {
		let data = { "name": name, "url": url };
		if (context) {
			data["context"] = context;
		}
		hostInterface.telemetryRegister(data);
	}

	this.setUrl = function (url) {
		hostInterface.telemetrySetUrl(url);
	}

	this.setName = function (name) {
		hostInterface.telemetrySetName(name);
	}

	this.setContext = function (context) {
		hostInterface.telemetrySetContext(context);
	}
}
IpcTelemetry.prototype = new Observable;

function IpcPython() {
	this.execute = function (code) {
		hostInterface.pythonExecute(code);
	};

	this.cancel = function () {
		hostInterface.pythonCancel();
	};

	this.compile = function (code) {
		hostInterface.pythonCompile(code);
	};

	this.initialize = function () {
		hostInterface.pythonInitialize();
	}
}
IpcPython.prototype = new Observable;

/*********End Extension Hooks*************/

/*********Begin IPC Setup*****************/

let hostInterface;
if (!hostInterface) {
	hostInterface = new HostInterface();
}

let loadIpc;
if (!loadIpc) {
	loadIpc = {};
}

(function (loadIpc) {
	loadIpc.setup = function setupIpc() {
		if (!window.ipcRenderer) {
			window.ipcRenderer = new IpcRenderer();
		}
	};

	loadIpc.setupCodeScreen = function setupCodeScreen() {
		if (!window.ipcCodeScreenRenderer) {
			window.ipcCodeScreenRenderer = new IpcCodeScreenRenderer();

			window.addEventListener("DOMContentLoaded", function () {
				window.ipcCodeScreenRenderer.contentLoaded();
			});
		}
	};

	loadIpc.setupLesson = function setupLessonApi() {
		if (!window.ipcLesson) {
			window.ipcLesson = new IpcLesson();
		}
	};

	loadIpc.setupWorldStorage = function setupWorldStorage() {
		if (!window.ipcWorldStorage) {
			window.ipcWorldStorage = new IpcWorldStorageApi();
			window.ipcWorldStorage.instantiate();
		}
	};

	loadIpc.setupTelemetry = function setupTelemetry() {
		if (!window.ipcTelemetry) {
			window.ipcTelemetry = new IpcTelemetry();
		}
	};

	loadIpc.setupPython = function setupPython() {
		if (!window.ipcPython) {
			window.ipcPython = new IpcPython();
			window.ipcPython.initialize();
		}
	};
})(loadIpc);

/*********End IPC Setup*******************/

// Moonlit: document-created setup (real host delegate calls
// these on load; doing it here lets setupCodeScreen's
// DOMContentLoaded listener fire contentLoaded).
try {
  loadIpc.setup();
  loadIpc.setupCodeScreen();
  loadIpc.setupTelemetry();
  loadIpc.setupWorldStorage();
  window.addEventListener('error', function (e) {
    try { window.chrome.webview.postMessage({ hostCommand: 'moonlit', methodName: 'windowError', payload: String((e && e.message) || e) }); } catch (_) {}
  });
} catch (e) { console.error('moonlit loadIpc setup', e); }

)MOONLITIPC";
        }

        // ------------------------------------------- STA internals
        void applyBoundsAndVisibility();
        void navigateTo(const std::string& url);
        void requestEnvironment();

        void setControllerVisible(bool visible) {
            if (!g_controller) return;
            using Fn = HRESULT(STDMETHODCALLTYPE*)(void*, BOOL);
            slot<Fn>(g_controller, 4)(g_controller,
                                      visible ? TRUE : FALSE);
        }

        void focusWebView() {
            if (!g_hwnd) return;
            SetForegroundWindow(g_hwnd);
            SetFocus(g_hwnd);
            if (g_controller) {
                // COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC = 0
                using Fn = HRESULT(STDMETHODCALLTYPE*)(void*, int);
                slot<Fn>(g_controller, 12)(g_controller, 0);
            }
        }

        void hideInternal(const char* why) {
            g_wantVisible = false;
            g_visible.store(false);
            if (g_hwnd) ShowWindow(g_hwnd, SW_HIDE);
            setControllerVisible(false);
            if (HWND game = findGameWindow())
                SetForegroundWindow(game);
            log::info("CodeBuilder WebView: 非表示にしました ({})",
                      why);
        }

        void showInternal() {
            g_wantVisible = true;
            std::string url;
            {
                std::scoped_lock lock(g_mutex);
                url = g_pendingUrl;
            }
            if (!g_env && !g_envRequested) requestEnvironment();
            if (g_webview && !url.empty() && url != g_currentUrl)
                navigateTo(url);
            applyBoundsAndVisibility();
            if (g_hwnd) {
                // Do not steal activation from the game: the
                // editor is click-to-focus, so Esc in game
                // still closes the screen (and tick hides us),
                // and single-player focus-loss pausing is not
                // triggered just by opening.
                ShowWindow(g_hwnd, SW_SHOWNOACTIVATE);
                SetWindowPos(g_hwnd, HWND_TOP, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE |
                                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
            }
            setControllerVisible(true);
            g_visible.store(true);
            log::info("CodeBuilder WebView: 表示しました "
                      "(url={} controller={})",
                      url.empty() ? g_currentUrl : url,
                      g_controller ? "ready" : "creating");
        }

        void applyBoundsAndVisibility() {
            if (!g_hwnd) return;
            RECT rc{};
            if (!gameClientRect(rc)) return;
            rc = webViewRect(rc);
            RECT cur{};
            GetWindowRect(g_hwnd, &cur);
            if (cur.left != rc.left || cur.top != rc.top ||
                cur.right != rc.right || cur.bottom != rc.bottom) {
                SetWindowPos(g_hwnd, nullptr, rc.left, rc.top,
                             rc.right - rc.left, rc.bottom - rc.top,
                             SWP_NOZORDER | SWP_NOACTIVATE);
                if (g_controller) {
                    using Fn = HRESULT(STDMETHODCALLTYPE*)(void*);
                    slot<Fn>(g_controller, 23)(g_controller);
                }
            }
            if (g_controller) {
                RECT bounds{0, 0, rc.right - rc.left,
                            rc.bottom - rc.top};
                using Fn = HRESULT(STDMETHODCALLTYPE*)(void*, RECT);
                slot<Fn>(g_controller, 6)(g_controller, bounds);
            }
        }

        void navigateTo(const std::string& url) {
            if (!g_webview || url.empty()) return;
            g_currentUrl = url;
            using Fn = HRESULT(STDMETHODCALLTYPE*)(void*,
                                                   const wchar_t*);
            const HRESULT hr =
                slot<Fn>(g_webview, 5)(g_webview, widen(url).c_str());
            log::info("CodeBuilder WebView: Navigate {} -> {}",
                      url, hrStr(hr));
        }

        void executeScriptLog(const wchar_t* script, const char* what);

        HRESULT STDMETHODCALLTYPE onAddScriptDone(void*, HRESULT hr,
                                                  const wchar_t* id) {
            log::info("CodeBuilder WebView: bridge script "
                      "AddScriptToExecuteOnDocumentCreated {} id={}",
                      hrStr(hr), id ? narrow(id) : std::string{});
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE onExecScriptDone(void*, HRESULT hr,
                                                   const wchar_t* result) {
            log::info("CodeBuilder WebView: ExecuteScript {} "
                      "result={}",
                      hrStr(hr),
                      result ? narrow(result) : std::string{"(null)"});
            return S_OK;
        }

        void executeScriptLog(const wchar_t* script, const char* what) {
            if (!g_webview) return;
            Handler* h = makeHandler(
                reinterpret_cast<void*>(&onExecScriptDone),
                &kIidExecScriptHandler);
            using Fn = HRESULT(STDMETHODCALLTYPE*)(void*,
                                                   const wchar_t*,
                                                   void*);
            const HRESULT hr =
                slot<Fn>(g_webview, 29)(g_webview, script, h);
            log::info("CodeBuilder WebView: ExecuteScript ({}) "
                      "queued {}",
                      what, hrStr(hr));
            handlerRelease(h);
        }

        HRESULT STDMETHODCALLTYPE onWebMessage(void*, void*,
                                               void* args) {
            if (!args) return S_OK;
            wchar_t* json = nullptr;
            using Fn = HRESULT(STDMETHODCALLTYPE*)(void*, wchar_t**);
            const HRESULT hr = slot<Fn>(args, 4)(args, &json);
            std::string msg = json ? narrow(json) : std::string{};
            if (json) CoTaskMemFree(json);
            log::info("CodeBuilder WebView: IPC受信 {} {}",
                      hrStr(hr),
                      msg.size() > 2000 ? msg.substr(0, 2000) + "..."
                                        : msg);
            // Answer on the spot (STA thread) for everything
            // except command execution, which must run on the
            // game thread via tick().
            std::string hostCommand, methodName, payload;
            jsonStringField(msg, "hostCommand", hostCommand);
            jsonStringField(msg, "methodName", methodName);
            const bool hasPayload =
                jsonStringField(msg, "payload", payload);
            if (hostCommand == "codeScreen" &&
                methodName == "contentLoaded") {
                // Fresh page: the simulator re-subscribes when
                // it starts; stale subscriptions from a previous
                // page must not receive PlayerMessage.
                clearSubscriptions("contentLoaded");
                clearPendingAgentResponses("contentLoaded");
                // Real host marks the screen visible and the
                // editor handshake completes; also answer with
                // an envelope so a waiting promise can resolve.
                queueExecScript(
                    L"(function(){try{if(window."
                    L"ipcCodeScreenRenderer&&window."
                    L"ipcCodeScreenRenderer.onShow)window."
                    L"ipcCodeScreenRenderer.onShow();}"
                    L"catch(e){}})()");
                respondFromApp(
                    envelopeResponse(
                        "", "event",
                        "{\"eventName\":\"contentLoaded\","
                        "\"properties\":{}}"),
                    "responseFromApp");
            } else if (hostCommand == "command" &&
                       methodName == "sendToHost") {
                std::string requestId, purpose, eventName;
                if (hasPayload) {
                    jsonStringField(payload, "requestId",
                                    requestId);
                    jsonStringField(payload, "messagePurpose",
                                    purpose);
                    jsonStringField(payload, "eventName",
                                    eventName);
                }
                if (purpose == "subscribe" ||
                    purpose == "unsubscribe") {
                    // Record it (PlayerMessage forwarding is
                    // gated on this) and ack with the same
                    // requestId, as before: no ack made the
                    // editor treat the host as dead.
                    if (!eventName.empty())
                        setSubscription(
                            eventName, purpose == "subscribe");
                    else
                        log::warn("CodeBuilder WebView: IPC {} "
                                  "eventName無し payload={}",
                                  purpose, payload);
                    respondCommand(requestId, 0, "");
                } else if (purpose == "action:agent") {
                    // MakeCode protocol 2.X sends agent blocks as
                    // header.messagePurpose="action:agent" with a
                    // commandLine body ("agent move forward"). This
                    // must reach the game's purpose dispatcher
                    // unchanged: it expects this envelope, not a
                    // commandRequest/commandResponse pair.
                    log::info("CodeBuilder WebView: IPC "
                              "action:agent requestId={} "
                              "payload={}",
                              requestId,
                              payload.size() > 1000
                                  ? payload.substr(0, 1000) + "..."
                                  : payload);
                    queueIpc(std::move(msg));
                } else if (purpose == "commandRequest") {
                    std::string line, name;
                    if (!hasPayload ||
                        !buildCommandLine(payload, line, name)) {
                        log::warn("CodeBuilder WebView: IPC "
                                  "commandRequestを解析できませ"
                                  "んでした payload={}",
                                  payload);
                        respondCommand(
                            requestId, -1,
                            "unparseable commandRequest "
                            "(see Moonlit log)");
                    } else if (answerLocalCommand(name,
                                                  requestId)) {
                        log::info("CodeBuilder WebView: IPC "
                                  "ローカル応答 name={} "
                                  "requestId={}",
                                  name, requestId);
                    } else {
                        // Game-thread forwarding via tick().
                        log::info("CodeBuilder WebView: IPC "
                                  "commandRequest name={} "
                                  "line='/{}' requestId={}",
                                  name, line, requestId);
                        queueIpc(std::move(msg));
                    }
                } else {
                    // ping / unknown envelope: ack + full log so
                    // the next real-hardware run can split it.
                    log::info("CodeBuilder WebView: IPC ack "
                              "purpose={} event={} requestId={} "
                              "payload={}",
                              purpose, eventName, requestId,
                              payload.size() > 1000
                                  ? payload.substr(0, 1000) +
                                        "..."
                                  : payload);
                    respondCommand(requestId, 0, "");
                }
            } else if (hostCommand == "worldStorage" &&
                       methodName == "instantiate") {
                // No stored projects in the self-hosted world:
                // answer with an empty list envelope instead of
                // leaving the editor waiting.
                respondFromApp(
                    envelopeResponse(
                        "", "event",
                        "{\"eventName\":\"worldStorage\","
                        "\"data\":[],\"properties\":{}}"),
                    "responseFromApp");
            } else if (hostCommand == "lesson.Progression" &&
                       methodName == "getState") {
                respondFromApp(
                    envelopeResponse(
                        "", "event",
                        "{\"eventName\":\"lesson.Progression\","
                        "\"data\":null,\"properties\":{}}"),
                    "responseFromApp");
            } else if (hostCommand == "python") {
                log::warn("CodeBuilder WebView: python IPCは未対応 "
                          "method={} (応答のみ返します)",
                          methodName);
                respondFromApp(
                    envelopeResponse(
                        "", "error",
                        "{\"statusCode\":-1,\"statusMessage\":"
                        "\"python not supported in self-hosted "
                        "Code Builder\"}"),
                    "responseFromApp");
            } else {
                // dismiss (tick hides), telemetry, isResetImplemented,
                // setCodeStatus, windowError, ...: queue for the
                // game-thread log/dismiss handling as before.
                queueIpc(std::move(msg));
            }
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE onNavCompleted(void*, void*,
                                                 void* args) {
            BOOL success = FALSE;
            int errorStatus = 0;
            if (args) {
                using FnB = HRESULT(STDMETHODCALLTYPE*)(void*, BOOL*);
                using FnI = HRESULT(STDMETHODCALLTYPE*)(void*, int*);
                slot<FnB>(args, 3)(args, &success);
                slot<FnI>(args, 4)(args, &errorStatus);
            }
            wchar_t* source = nullptr;
            if (g_webview) {
                using Fn = HRESULT(STDMETHODCALLTYPE*)(void*,
                                                       wchar_t**);
                slot<Fn>(g_webview, 4)(g_webview, &source);
            }
            log::info("CodeBuilder WebView: NavigationCompleted "
                      "success={} webErrorStatus={} source={}",
                      success != FALSE, errorStatus,
                      source ? narrow(source) : std::string{});
            if (source) CoTaskMemFree(source);
            if (success) {
                // Bridge is set up at document-created time;
                // report what the page actually sees, and if
                // setup somehow did not run, run it now and
                // fire contentLoaded manually (DOMContentLoaded
                // has already passed by NavigationCompleted).
                executeScriptLog(
                    L"(function(){try{"
                    L"var had=!!(window.ipcRenderer&&window.ipcRenderer.sendToHost);"
                    L"if(!had&&typeof loadIpc!=='undefined'){loadIpc.setup();loadIpc.setupCodeScreen();loadIpc.setupTelemetry();loadIpc.setupWorldStorage();}"
                    L"if(window.ipcCodeScreenRenderer&&document.readyState!=='loading'&&!window.__moonlitContentLoaded){window.__moonlitContentLoaded=true;window.ipcCodeScreenRenderer.contentLoaded();}"
                    L"return JSON.stringify({hadIpcRenderer:had,"
                    L"ipcRenderer:typeof window.ipcRenderer,"
                    L"sendToHost:typeof (window.ipcRenderer&&window.ipcRenderer.sendToHost),"
                    L"on:typeof (window.ipcRenderer&&window.ipcRenderer.on),"
                    L"responseFromApp:typeof (window.ipcRenderer&&window.ipcRenderer.responseFromApp),"
                    L"ipcCodeScreenRenderer:typeof window.ipcCodeScreenRenderer,"
                    L"loadIpc:(typeof loadIpc),readyState:document.readyState});"
                    L"}catch(e){return 'error: '+e;}})()",
                    "ipc bridge diagnostic");
            }
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE onProcessFailed(void*, void*,
                                                  void* args) {
            int kind = -1;
            if (args) {
                using Fn = HRESULT(STDMETHODCALLTYPE*)(void*, int*);
                slot<Fn>(args, 3)(args, &kind);
            }
            log::error("CodeBuilder WebView: ProcessFailed kind={} "
                       "(ウィンドウを閉じます。ゲームは継続します)",
                       kind);
            hideInternal("ProcessFailed");
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE onAccelKey(void*, void*, void* args) {
            if (!args) return S_OK;
            int kind = -1;
            unsigned vk = 0;
            using FnI = HRESULT(STDMETHODCALLTYPE*)(void*, int*);
            using FnU = HRESULT(STDMETHODCALLTYPE*)(void*, unsigned*);
            slot<FnI>(args, 3)(args, &kind);
            slot<FnU>(args, 4)(args, &vk);
            // COREWEBVIEW2_KEY_EVENT_KIND_KEY_DOWN = 0,
            // SYSTEM_KEY_DOWN = 2. Escape is always an
            // accelerator, so this is the reliable Esc path
            // while the WebView has focus.
            if (vk == VK_ESCAPE && (kind == 0 || kind == 2)) {
                using FnB = HRESULT(STDMETHODCALLTYPE*)(void*, BOOL);
                slot<FnB>(args, 8)(args, TRUE);  // put_Handled
                log::info("CodeBuilder WebView: Esc "
                          "(AcceleratorKeyPressed)");
                hideInternal("Esc");
            }
            return S_OK;
        }

        void wireWebViewEvents() {
            if (!g_webview || !g_controller) return;
            struct Ev {
                int         slotIndex;
                void*       invoke;
                const GUID* iid;
                const char* name;
                void*       target;  // webview or controller
            };
            const Ev events[] = {
                {34, reinterpret_cast<void*>(&onWebMessage),
                 &kIidWebMessageHandler, "WebMessageReceived",
                 g_webview},
                {15, reinterpret_cast<void*>(&onNavCompleted),
                 &kIidNavCompletedHandler, "NavigationCompleted",
                 g_webview},
                {25, reinterpret_cast<void*>(&onProcessFailed),
                 &kIidProcessFailedHandler, "ProcessFailed",
                 g_webview},
                {19, reinterpret_cast<void*>(&onAccelKey),
                 &kIidAccelHandler, "AcceleratorKeyPressed",
                 g_controller},
            };
            for (const auto& ev : events) {
                Handler* h = makeHandler(ev.invoke, ev.iid);
                std::int64_t token = 0;
                using Fn = HRESULT(STDMETHODCALLTYPE*)(
                    void*, void*, std::int64_t*);
                const HRESULT hr = slot<Fn>(ev.target, ev.slotIndex)(
                    ev.target, h, &token);
                log::info("CodeBuilder WebView: add_{} {}",
                          ev.name, hrStr(hr));
                handlerRelease(h);
            }
        }

        void configureSettings() {
            if (!g_webview) return;
            void* settings = nullptr;
            using GetFn = HRESULT(STDMETHODCALLTYPE*)(void*, void**);
            HRESULT hr = slot<GetFn>(g_webview, 3)(g_webview,
                                                   &settings);
            if (FAILED(hr) || !settings) {
                log::warn("CodeBuilder WebView: get_Settings {}",
                          hrStr(hr));
                return;
            }
            using PutFn = HRESULT(STDMETHODCALLTYPE*)(void*, BOOL);
            slot<PutFn>(settings, 4)(settings, TRUE);   // script
            slot<PutFn>(settings, 6)(settings, TRUE);   // web msg
            slot<PutFn>(settings, 10)(settings, FALSE); // status bar
            slot<PutFn>(settings, 12)(settings, TRUE);  // devtools
            comRelease(settings);
        }

        HRESULT STDMETHODCALLTYPE onControllerDone(void*, HRESULT hr,
                                                   void* controller) {
            log::info("CodeBuilder WebView: controller作成完了 {} "
                      "controller={:p}",
                      hrStr(hr), controller);
            if (FAILED(hr) || !controller) {
                ui::toast("Code Builder WebViewを作成できません"
                          "でした (ログ参照)",
                          9000);
                return S_OK;
            }
            g_controller = controller;
            comAddRef(g_controller);
            using GetFn = HRESULT(STDMETHODCALLTYPE*)(void*, void**);
            void* webview = nullptr;
            hr = slot<GetFn>(g_controller, 25)(g_controller,
                                               &webview);
            if (FAILED(hr) || !webview) {
                log::error("CodeBuilder WebView: get_CoreWebView2 {}",
                           hrStr(hr));
                return S_OK;
            }
            g_webview = webview;  // owned reference from getter
            configureSettings();
            wireWebViewEvents();
            {
                Handler* h = makeHandler(
                    reinterpret_cast<void*>(&onAddScriptDone),
                    &kIidAddScriptHandler);
                using Fn = HRESULT(STDMETHODCALLTYPE*)(
                    void*, const wchar_t*, void*);
                const HRESULT shr = slot<Fn>(g_webview, 27)(
                    g_webview, bridgeScript(), h);
                log::info("CodeBuilder WebView: bridge注入 "
                          "AddScript {}",
                          hrStr(shr));
                handlerRelease(h);
            }
            std::string url;
            {
                std::scoped_lock lock(g_mutex);
                url = g_pendingUrl;
            }
            if (!url.empty()) navigateTo(url);
            applyBoundsAndVisibility();
            setControllerVisible(g_wantVisible);
            return S_OK;
        }

        HRESULT STDMETHODCALLTYPE onEnvDone(void*, HRESULT hr,
                                            void* env) {
            log::info("CodeBuilder WebView: environment作成完了 {} "
                      "env={:p}",
                      hrStr(hr), env);
            if (FAILED(hr) || !env) {
                ui::toast("Code Builder WebView2環境を作成でき"
                          "ませんでした (ログ参照)",
                          9000);
                return S_OK;
            }
            g_env = env;
            comAddRef(g_env);
            Handler* h = makeHandler(
                reinterpret_cast<void*>(&onControllerDone),
                &kIidControllerHandler);
            using Fn = HRESULT(STDMETHODCALLTYPE*)(void*, HWND,
                                                   void*);
            hr = slot<Fn>(g_env, 3)(g_env, g_hwnd, h);
            log::info("CodeBuilder WebView: "
                      "CreateCoreWebView2Controller {}",
                      hrStr(hr));
            handlerRelease(h);
            return S_OK;
        }

        void requestEnvironment() {
            g_envRequested = true;
            std::wstring used;
            g_loader = loadLoader(used);
            if (!g_loader) {
                log::error("CodeBuilder WebView: WebView2Loader.dll "
                           "が見つかりません (exe隣 / WindowsApps "
                           "Microsoft.MinecraftUWP_* / 検索パス)");
                ui::toast("Code Builder: WebView2Loader.dll が"
                          "見つかりません",
                          9000);
                return;
            }
            log::info("CodeBuilder WebView: loader {}",
                      narrow(used.c_str()));
            using CreateFn = HRESULT(STDMETHODCALLTYPE*)(
                const wchar_t*, const wchar_t*, void*, void*);
            auto create = reinterpret_cast<CreateFn>(GetProcAddress(
                g_loader, "CreateCoreWebView2EnvironmentWithOptions"));
            if (!create) {
                log::error("CodeBuilder WebView: "
                           "CreateCoreWebView2EnvironmentWithOptions "
                           "がloaderにありません ({})",
                           GetLastError());
                return;
            }
            const std::wstring folder = userDataFolder();
            log::info("CodeBuilder WebView: userDataFolder={}",
                      narrow(folder.c_str()));
            Handler* h = makeHandler(
                reinterpret_cast<void*>(&onEnvDone), &kIidEnvHandler);
            const HRESULT hr = create(
                nullptr, folder.empty() ? nullptr : folder.c_str(),
                nullptr, h);
            log::info("CodeBuilder WebView: "
                      "CreateCoreWebView2EnvironmentWithOptions {}",
                      hrStr(hr));
            handlerRelease(h);
            if (FAILED(hr))
                ui::toast("Code Builder WebView2環境の作成に失敗"
                          "しました (ログ参照)",
                          9000);
        }

        // ------------------------------------------------ window
        // Small close affordance painted in the top-right
        // corner; the WebView covers the whole client area, so
        // this is only visible before the control exists or if
        // it failed. Esc is the primary close path.
        void paintPlaceholder(HWND hwnd) {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            RECT rc{};
            GetClientRect(hwnd, &rc);
            HBRUSH brush = CreateSolidBrush(RGB(24, 24, 28));
            FillRect(dc, &rc, brush);
            DeleteObject(brush);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(235, 235, 245));
            const wchar_t* text =
                L"Code Builder (MakeCode) loading...  Esc: close";
            TextOutW(dc, 24, 24, text,
                     static_cast<int>(std::wcslen(text)));
            EndPaint(hwnd, &ps);
        }

        LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp,
                                 LPARAM lp) {
            switch (msg) {
            case kWmShow:
                showInternal();
                return 0;
            case kWmHide:
                hideInternal("hide()");
                return 0;
            case kWmExec: {
                std::vector<std::wstring> scripts;
                {
                    std::scoped_lock lock(g_mutex);
                    scripts.swap(g_execQueue);
                }
                for (const auto& script : scripts)
                    executeScriptLog(script.c_str(),
                                     "ipc response");
                return 0;
            }
            case WM_TIMER:
                if (g_wantVisible) {
                    // Follow game window move/resize, and hide
                    // when the game is no longer foreground
                    // (alt-tab) so we never cover other apps.
                    // Our own window being foreground counts as
                    // "in game" here.
                    const HWND fg = GetForegroundWindow();
                    if (fg != hwnd && !window::isGameWindow(fg)) {
                        if (IsWindowVisible(hwnd))
                            ShowWindow(hwnd, SW_HIDE);
                        setControllerVisible(false);
                    } else {
                        if (!IsWindowVisible(hwnd))
                            ShowWindow(hwnd, SW_SHOWNOACTIVATE);
                        setControllerVisible(true);
                        applyBoundsAndVisibility();
                    }
                }
                return 0;
            case WM_ACTIVATE:
                if (LOWORD(wp) != WA_INACTIVE) focusWebView();
                return 0;
            case WM_KEYDOWN:
                if (wp == VK_ESCAPE) {
                    hideInternal("Esc (host window)");
                    return 0;
                }
                break;
            case WM_CLOSE:
                hideInternal("WM_CLOSE");
                return 0;
            case WM_PAINT:
                paintPlaceholder(hwnd);
                return 0;
            case WM_ERASEBKGND:
                return 1;
            case WM_DESTROY:
                return 0;
            default:
                break;
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        }

        void teardownSta() {
            if (g_controller) {
                using Fn = HRESULT(STDMETHODCALLTYPE*)(void*);
                slot<Fn>(g_controller, 24)(g_controller);  // Close
            }
            comRelease(g_webview);
            comRelease(g_controller);
            comRelease(g_env);
            if (g_hwnd) {
                KillTimer(g_hwnd, kTimerId);
                DestroyWindow(g_hwnd);
                g_hwnd = nullptr;
            }
            // The loader stays loaded for the process lifetime:
            // WebView2 may still have threads/callbacks in it,
            // and FreeLibrary here is a known crash source.
        }

        void threadMain() {
            g_threadId = GetCurrentThreadId();
            const HRESULT coHr = CoInitializeEx(
                nullptr, COINIT_APARTMENTTHREADED);
            log::info("CodeBuilder WebView: STA thread開始 "
                      "CoInitializeEx {}",
                      hrStr(coHr));

            HINSTANCE inst = GetModuleHandleW(nullptr);
            HMODULE self = nullptr;
            GetModuleHandleExW(
                GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                    GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCWSTR>(&threadMain), &self);
            // Unique class name per injection (overlay.cpp
            // precedent: a stale class keeps a dead WndProc).
            std::swprintf(g_className, std::size(g_className),
                          L"MoonlitCbWebView_%p_%llu",
                          static_cast<void*>(self),
                          static_cast<unsigned long long>(
                              GetTickCount64()));
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof(wc);
            wc.lpfnWndProc = &wndProc;
            wc.hInstance = inst;
            wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
            wc.lpszClassName = g_className;
            if (!RegisterClassExW(&wc)) {
                log::error("CodeBuilder WebView: RegisterClassExW "
                           "失敗 ({})",
                           GetLastError());
                if (SUCCEEDED(coHr)) CoUninitialize();
                return;
            }

            RECT rc{0, 0, 1280, 720};
            if (gameClientRect(rc)) rc = webViewRect(rc);
            HWND owner = findGameWindow();
            // Borderless owned top-level window. Owned (not
            // child) so input/focus behave like a normal app
            // window and the game cannot swallow clicks; owned
            // so it stays above the game and minimizes with it.
            // No WS_EX_TOPMOST: it must not cover other apps.
            HWND hwnd = CreateWindowExW(
                WS_EX_TOOLWINDOW, g_className, L"Code Builder",
                WS_POPUP, rc.left, rc.top, rc.right - rc.left,
                rc.bottom - rc.top, owner, nullptr, inst, nullptr);
            if (!hwnd) {
                log::error("CodeBuilder WebView: CreateWindowExW "
                           "失敗 ({})",
                           GetLastError());
                UnregisterClassW(g_className, inst);
                if (SUCCEEDED(coHr)) CoUninitialize();
                return;
            }
            {
                std::scoped_lock lock(g_mutex);
                g_hwnd = hwnd;
            }
            ShowWindow(hwnd, SW_HIDE);
            SetTimer(hwnd, kTimerId, 250, nullptr);
            log::info("CodeBuilder WebView: host window {:p} "
                      "owner(game)={:p}",
                      static_cast<void*>(hwnd),
                      static_cast<void*>(owner));

            MSG msg{};
            while (!g_stop.load()) {
                const BOOL got = GetMessageW(&msg, nullptr, 0, 0);
                if (got == 0 || got == -1) break;
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }

            teardownSta();
            {
                std::scoped_lock lock(g_mutex);
                g_hwnd = nullptr;
            }
            g_visible.store(false);
            UnregisterClassW(g_className, inst);
            if (SUCCEEDED(coHr)) CoUninitialize();
            log::info("CodeBuilder WebView: STA thread終了");
        }

        void ensureThread() {
            std::scoped_lock lock(g_mutex);
            if (g_thread.joinable()) return;
            g_stop.store(false);
            g_thread = std::thread(threadMain);
        }

        void postToHost(UINT msg) {
            HWND hwnd = nullptr;
            DWORD tid = 0;
            {
                std::scoped_lock lock(g_mutex);
                hwnd = g_hwnd;
                tid = g_threadId;
            }
            if (hwnd) {
                PostMessageW(hwnd, msg, 0, 0);
            } else if (tid) {
                // Window not created yet: retry shortly via a
                // detached waiter is overkill; the show() call
                // below polls briefly instead.
                (void)tid;
            }
        }

    } // namespace

    void deliverNativeResponse(const std::string& script) {
        if (script.empty() || script.size() > 16384) {
            log::warn("CodeBuilder WebView: companion応答が空または"
                      "長すぎるため無視します ({} bytes)",
                      script.size());
            return;
        }
        std::string requestId, messagePurpose;
        int statusCode = -1;
        if (!parseNativeResponse(script, requestId, statusCode,
                                 messagePurpose)) {
            log::warn("CodeBuilder WebView: companion応答の形式を"
                      "検証できないため無視します ({} bytes)",
                      script.size());
            return;
        }
        log::info("CodeBuilder WebView: companion response "
                  "purpose={} requestId={} statusCode={}",
                  messagePurpose, requestId, statusCode);
        // Exactly what the real host would execute in its CEF view.
        // The script is produced by game code, not by the page.
        queueExecScript(widen(script));
        // Legacy 1.1 agent requests wait for an AgentCommand event.
        // Protocol 2.X action:agent results resolve the waiting agent
        // command directly; do not synthesize a second response for
        // them (it would be neither an AgentCommand event nor the
        // action:agent message the runtime is waiting for).
        const std::string agentName =
            messagePurpose == "commandResponse"
                ? takePendingAgentResponse(requestId)
                : std::string{};
        if (!agentName.empty()) {
            const bool ok = statusCode == 0;
            const std::string result = ok ? "true" : "false";
            const std::string body =
                "{\"eventName\":\"AgentCommand\",\"command\":\"" +
                jsonEscape(agentName) + "\",\"result\":" + result +
                ",\"statusCode\":" +
                std::to_string(statusCode) +
                ",\"statusMessage\":\"\",\"measurements\":null,"
                "\"properties\":{\"command\":\"" +
                jsonEscape(agentName) + "\",\"result\":" + result +
                ",\"statusCode\":" + std::to_string(statusCode) +
                "}}";
            respondFromApp(envelopeResponse(requestId, "event",
                                            body, "AgentCommand"),
                           "AgentCommand");
            log::info("CodeBuilder WebView: AgentCommand event "
                      "sent after companion response name={} "
                      "requestId={} statusCode={}",
                      agentName, requestId, statusCode);
        }
    }

    void injectMakeCodeCommandRequestForTest(
        const std::string& requestId, const std::string& name,
        const std::string& inputJson) {
        const std::string payload =
            "{\"header\":{\"requestId\":\"" +
            jsonEscape(requestId) +
            "\",\"messagePurpose\":\"commandRequest\","
            "\"version\":1,\"messageType\":\"commandRequest\"},"
            "\"body\":{\"input\":" + inputJson +
            ",\"origin\":{\"type\":\"player\"},\"name\":\"" +
            jsonEscape(name) +
            "\",\"version\":1,\"overload\":\"default\"}}";
        const std::string message =
            "{\"hostCommand\":\"command\","
            "\"methodName\":\"sendToHost\",\"payload\":\"" +
            jsonEscape(payload) + "\"}";
        queueIpc(message);
        log::info("CodeBuilder WebView: test commandRequest "
                  "requestId={} name={} input={}",
                  requestId, name, inputJson);
    }

    void show(const std::string& url) {
        if (!g_chatListenerRegistered.exchange(true)) {
            chatinput::setSentLineListener(
                [](const std::string& text) {
                    onUserChatLine(text);
                });
            log::info("CodeBuilder WebView: PlayerMessage用"
                      "チャット送信リスナーを登録しました "
                      "(chatinput active={})",
                      chatinput::active());
        }
        if (!url.empty()) {
            std::scoped_lock lock(g_mutex);
            g_pendingUrl = url;
        }
        ensureThread();
        // The window may not exist yet on first show; wait a
        // bounded moment (game thread, ~1s worst case) rather
        // than dropping the request.
        for (int i = 0; i < 100; ++i) {
            HWND hwnd = nullptr;
            {
                std::scoped_lock lock(g_mutex);
                hwnd = g_hwnd;
            }
            if (hwnd) {
                PostMessageW(hwnd, kWmShow, 0, 0);
                return;
            }
            Sleep(10);
        }
        log::warn("CodeBuilder WebView: host windowが生成され"
                  "なかったため表示を諦めました");
    }

    void hide() {
        if (!visible()) return;
        postToHost(kWmHide);
    }

    bool visible() { return g_visible.load(); }

    void onBlockPlaced(const std::string& itemId, int aux) {
        if (!g_blockPlacedSubscribed.load()) return;
        std::scoped_lock lock(g_placedMutex);
        if (g_placedQueue.size() < 64)
            g_placedQueue.push_back(PlacedEvent{itemId, aux});
    }

    void tick() {
        drainPlacedEvents();
        sendPositionCommand(false);
        std::vector<std::string> msgs;
        {
            std::scoped_lock lock(g_mutex);
            msgs.swap(g_ipcQueue);
        }
        for (const auto& m : msgs) {
            std::string hostCommand, methodName, payload;
            jsonStringField(m, "hostCommand", hostCommand);
            jsonStringField(m, "methodName", methodName);
            const bool hasPayload =
                jsonStringField(m, "payload", payload);
            if (hostCommand == "codeScreen" &&
                methodName == "dismiss") {
                log::info("CodeBuilder WebView: codeScreen/dismiss "
                          "-> 非表示 + code_screenも閉じます");
                hide();
                // Play/run in MakeCode dismisses the WebView;
                // the game UI screen (code_screen) must close
                // with it or it stays as an empty shell over
                // the world (user report 2026-12-20 16:14).
                // No verified popScreen slot is pinned, so
                // synthesize the same Esc that closes the
                // screen manually; SendInput reaches the
                // GameInput polling path like a physical key.
                INPUT inputs[2]{};
                inputs[0].type = INPUT_KEYBOARD;
                inputs[0].ki.wVk = VK_ESCAPE;
                inputs[1].type = INPUT_KEYBOARD;
                inputs[1].ki.wVk = VK_ESCAPE;
                inputs[1].ki.dwFlags = KEYEVENTF_KEYUP;
                SendInput(2, inputs, sizeof(INPUT));
            } else if (hostCommand == "command" &&
                       methodName == "sendToHost" && hasPayload) {
                // Agent/editor command: forward through the
                // game's own typed slash-command path on 70/71
                // (slash handler with the captured CI triple, or
                // the internal execute wrapper when no chat line
                // was ever sent; never a TextPacket, which typed
                // slash commands do not use), then answer
                // commandResponse with the same requestId.
                // statusCode 0 means the line was handed to the
                // game; the execute result byte is in the
                // chatinput log line.
                // Structured name+input and commandLine forms
                // both go through buildCommandLine; local
                // queries were already answered on the STA
                // thread and never reach here.
                std::string requestId, purpose, line, name;
                jsonStringField(payload, "requestId", requestId);
                jsonStringField(payload, "messagePurpose", purpose);
                if (purpose == "action:agent") {
                    // Protocol 2.X agent block. Pass the envelope to
                    // the game's purpose dispatcher; it returns the
                    // action:agent result which the MakeCode runtime
                    // resolves through resolvePendingAgentCommand.
                    log::info("CodeBuilder WebView: IPC "
                              "agentAction requestId={} payload={}",
                              requestId,
                              payload.size() > 1200
                                  ? payload.substr(0, 1200) + "..."
                                  : payload);
                    if (mc::companion::ready()) {
                        std::string err;
                        if (mc::companion::submitPayload(payload, err)) {
                            log::info("CodeBuilder WebView: "
                                      "agentAction転送 requestId={} "
                                      "route=companion",
                                      requestId);
                        } else {
                            log::warn("CodeBuilder WebView: "
                                      "agentAction転送失敗 requestId={} "
                                      "({})",
                                      requestId, err);
                            respondCommand(requestId, -1,
                                           "companion action:agent "
                                           "submit failed");
                        }
                    } else {
                        log::warn("CodeBuilder WebView: "
                                  "agentAction requestId={} は"
                                  "companion未初期化のため実行"
                                  "できません",
                                  requestId);
                        respondCommand(requestId, -1,
                                       "companion service not ready");
                    }
                    continue;
                }
                if (!buildCommandLine(payload, line, name)) {
                    log::warn("CodeBuilder WebView: IPCコマンド"
                              "解析失敗 payload={}",
                              payload);
                    respondCommand(requestId, -1,
                                   "unparseable commandRequest "
                                   "(see Moonlit log)");
                    continue;
                }
                std::string slashLine = "/" + line;
                // Builder-origin workaround (2026-12-20
                // 16:41 log): PositionCommand is subscribed
                // and sent every 500ms with the real player
                // position, yet MakeCode still computes
                // fill/setblock world coords from origin
                // (0,0,0) ('/fill -28 0 0 -28 5 0'), which
                // the game rejects as outside the world.
                // Until the exact PositionCommand body shape
                // MakeCode accepts is pinned, offset absolute
                // block coords by the player block position.
                if (name == "fill" || name == "setblock" ||
                    name == "testforblock" || name == "clone") {
                    float pos[3]{};
                    if (chatinput::localPlayerPosition(pos)) {
                        std::istringstream iss(line);
                        std::vector<std::string> tok;
                        std::string t;
                        while (iss >> t) tok.push_back(t);
                        const int ncoord =
                            (name == "fill" || name == "clone")
                                ? 6 : 3;
                        bool ok = tok.size() >
                                  static_cast<size_t>(ncoord);
                        for (int i = 1; ok && i <= ncoord; ++i) {
                            char* end = nullptr;
                            std::strtol(tok[i].c_str(), &end, 10);
                            ok = end && *end == '\0';
                        }
                        if (ok) {
                            const long off[3] = {
                                static_cast<long>(std::floor(pos[0])),
                                static_cast<long>(std::floor(pos[1])),
                                static_cast<long>(std::floor(pos[2]))};
                            for (int i = 1; i <= ncoord; ++i)
                                tok[i] = std::to_string(
                                    std::strtol(tok[i].c_str(),
                                                nullptr, 10) +
                                    off[(i - 1) % 3]);
                            std::string rebuilt;
                            for (size_t i = 0; i < tok.size(); ++i) {
                                if (i) rebuilt += ' ';
                                rebuilt += tok[i];
                            }
                            log::info("CodeBuilder WebView: "
                                      "builder origin offset "
                                      "'{}' -> '{}'",
                                      slashLine, rebuilt);
                            slashLine = "/" + rebuilt;
                        }
                    }
                }
                // Query commands (IF conditions): MakeCode
                // branches on the commandResponse result, so
                // an always-0 ack makes testforblock always
                // read as match/no-match wrongly (2026-12-20
                // 16:58 IF body never ran; log shows
                // testforblock flowing_water/water answered
                // statusCode 0 with no result field on the
                // pre-doc124 DLL). Run these through the
                // execute wrapper and answer with the real
                // success byte.
                const bool isQuery =
                    name == "testforblock" ||
                    name == "testforblocks";
                // Protocol 2.X command requests carry body.commandLine;
                // legacy 1.1 requests carry body.name/input. Only the
                // legacy form waits for an AgentCommand event. In 2.X
                // agent blocks use the action:agent branch above, and
                // "agent create" is an ordinary commandRequest resolved
                // by its commandResponse.
                const bool commandLineForm =
                    payload.find("\"commandLine\"") !=
                    std::string::npos;
                const bool legacyStructuredAgent =
                    !commandLineForm &&
                    line.rfind("agent ", 0) == 0;
                bool querySuccess = false;
                bool sent = false;
                bool viaCompanion = false;
                // Companion-origin path: the real Education host hands
                // commandRequest payloads to the companion service, whose
                // command queue builds a companion origin. The exe only
                // reads body.commandLine + body.version, so the
                // structured request converted above is re-encoded as a
                // commandLine request. Queries stay on the direct
                // execute-wrapper path for now because their real
                // result byte is needed for IF conditions.
                if (!isQuery && mc::companion::ready()) {
                    if (legacyStructuredAgent)
                        addPendingAgentResponse(
                            requestId,
                            name.empty() ? std::string("agent")
                                         : name);
                    std::string companionError;
                    if (mc::companion::submitCommandLine(
                            requestId, slashLine, companionError)) {
                        sent = true;
                        viaCompanion = true;
                    } else {
                        if (legacyStructuredAgent)
                            removePendingAgentResponse(requestId);
                        log::warn("CodeBuilder WebView: companion "
                                  "転送に失敗したため従来経路へ"
                                  "フォールバックします ({})",
                                  companionError);
                    }
                }
                if (!sent) {
                    sent = isQuery
                        ? chatinput::sendLineWithResult(
                              slashLine, &querySuccess)
                        : chatinput::sendLine(slashLine);
                }
                log::info("CodeBuilder WebView: IPCコマンド転送 "
                          "name={} '{}' -> {} requestId={} "
                          "route={} payload={}",
                          name, slashLine,
                          sent ? "送信" : "送信不可", requestId,
                          viaCompanion ? "companion" : "player-origin",
                          payload.size() > 1000
                              ? payload.substr(0, 1000) + "..."
                              : payload);
                if (!sent)
                    log::warn("CodeBuilder WebView: コマンドを"
                              "転送できませんでした (chatinput "
                              "active={}; 理由は直前の chatinput "
                              "ログ)",
                              chatinput::active());
                if (isQuery && sent)
                    log::info("CodeBuilder WebView: query "
                              "name={} success={}",
                              name, querySuccess);
                // Companion requests are answered by the service's
                // own response functor (exactly the commandResponse
                // the Education host sends); do not synthesize a
                // second response for the same requestId.
                if (!viaCompanion) {
                    if (isQuery && sent) {
                        respondQueryResult(requestId, querySuccess);
                    } else {
                        respondCommand(
                            requestId, !sent ? -1 : 0,
                            sent ? std::string{}
                                 : "command could not be sent "
                                   "(see Moonlit log)");
                    }
                }
                // Agent completion event (2026-12-20 16:41
                // log): MakeCode subscribes AgentCommand
                // right before agent ops and the sequence
                // stops after place (requestId 12, no 13)
                // despite a statusCode 0 commandResponse.
                // Agent blocks wait for the AgentCommand
                // event, which we never sent. For the companion
                // path the event is emitted by deliverNativeResponse
                // after the real commandResponse.
                if (!viaCompanion && sent &&
                    legacyStructuredAgent) {
                    const std::string body =
                        "{\"eventName\":\"AgentCommand\","
                        "\"command\":\"" + jsonEscape(name) +
                        "\",\"result\":true,"
                        "\"statusCode\":0,"
                        "\"statusMessage\":\"\","
                        "\"measurements\":null,"
                        "\"properties\":{\"command\":\"" +
                        jsonEscape(name) +
                        "\",\"result\":true,"
                        "\"statusCode\":0}}";
                    respondFromApp(
                        envelopeResponse(requestId, "event",
                                         body, "AgentCommand"),
                        "AgentCommand");
                    log::info("CodeBuilder WebView: "
                              "AgentCommand event sent name={}",
                              name);
                }
            } else {
                log::info("CodeBuilder WebView: IPC {} {}",
                          hostCommand, methodName);
            }
        }
    }

    void shutdown() {
        chatinput::setSentLineListener({});
        g_chatListenerRegistered.store(false);
        clearSubscriptions("shutdown");
        std::thread thread;
        DWORD tid = 0;
        {
            std::scoped_lock lock(g_mutex);
            if (!g_thread.joinable()) return;
            thread = std::move(g_thread);
            tid = g_threadId;
        }
        g_stop.store(true);
        if (tid) PostThreadMessageW(tid, WM_QUIT, 0, 0);
        if (thread.joinable()) thread.join();
        std::scoped_lock lock(g_mutex);
        g_threadId = 0;
        g_hwnd = nullptr;
    }

} // namespace mc::cbwebview
