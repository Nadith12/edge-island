// DevTools client for the pane.
//
// Stage 1 needs three things from the pane that have no supported Win32 answer:
//   1. read the playlist links the signed-in pages already render,
//   2. start playback of a picked playlist,
//   3. get rid of a beforeunload handler before closing, so Exit cannot hang.
// All three are done over the browser's own DevTools protocol on loopback, in
// the pane's own profile and session. Nothing is copied out of Brave: no
// cookies are read, no tokens, no Google API client, no filter engine.
#include "music.h"

#include <winhttp.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#pragma comment(lib, "winhttp.lib")

namespace music {
namespace cdp {

namespace {

std::string toUtf8(const std::wstring& value) {
    if (value.empty()) return {};
    int need = WideCharToMultiByte(CP_UTF8, 0, value.c_str(), int(value.size()), nullptr, 0, nullptr, nullptr);
    if (need <= 0) return {};
    std::string out(size_t(need), 0);
    WideCharToMultiByte(CP_UTF8, 0, value.c_str(), int(value.size()), out.data(), need, nullptr, nullptr);
    return out;
}

std::wstring fromUtf8(const std::string& value) {
    if (value.empty()) return {};
    int need = MultiByteToWideChar(CP_UTF8, 0, value.c_str(), int(value.size()), nullptr, 0);
    if (need <= 0) return {};
    std::wstring out(size_t(need), 0);
    MultiByteToWideChar(CP_UTF8, 0, value.c_str(), int(value.size()), out.data(), need);
    return out;
}

void appendUtf8(std::string& out, unsigned cp) {
    if (cp < 0x80) {
        out += char(cp);
    } else if (cp < 0x800) {
        out += char(0xC0 | (cp >> 6));
        out += char(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += char(0xE0 | (cp >> 12));
        out += char(0x80 | ((cp >> 6) & 0x3F));
        out += char(0x80 | (cp & 0x3F));
    } else {
        out += char(0xF0 | (cp >> 18));
        out += char(0x80 | ((cp >> 12) & 0x3F));
        out += char(0x80 | ((cp >> 6) & 0x3F));
        out += char(0x80 | (cp & 0x3F));
    }
}

struct Node {
    enum class Kind { Null, Bool, Number, String, Array, Object } kind{Kind::Null};
    bool boolean{};
    double number{};
    std::string text;
    std::vector<Node> items;
    std::vector<std::pair<std::string, Node>> fields;

    const Node* find(const char* key) const {
        for (const auto& field : fields)
            if (field.first == key) return &field.second;
        return nullptr;
    }
};

struct Parser {
    const std::string& in;
    size_t at{};

    void skip() {
        while (at < in.size()) {
            char c = in[at];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++at;
            } else {
                break;
            }
        }
    }

    bool literal(const char* text) {
        size_t length = strlen(text);
        if (in.compare(at, length, text) != 0) return false;
        at += length;
        return true;
    }

    bool parseString(std::string& out) {
        if (at >= in.size() || in[at] != '"') return false;
        ++at;
        while (at < in.size()) {
            char c = in[at++];
            if (c == '"') return true;
            if (c != '\\') {
                out += c;
                continue;
            }
            if (at >= in.size()) return false;
            char esc = in[at++];
            switch (esc) {
            case '"': out += '"'; break;
            case '\\': out += '\\'; break;
            case '/': out += '/'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'n': out += '\n'; break;
            case 'r': out += '\r'; break;
            case 't': out += '\t'; break;
            case 'u': {
                if (at + 4 > in.size()) return false;
                unsigned cp = 0;
                for (int i = 0; i < 4; ++i) {
                    char h = in[at++];
                    cp <<= 4;
                    if (h >= '0' && h <= '9') cp |= unsigned(h - '0');
                    else if (h >= 'a' && h <= 'f') cp |= unsigned(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F') cp |= unsigned(h - 'A' + 10);
                    else return false;
                }
                if (cp >= 0xD800 && cp <= 0xDBFF && at + 6 <= in.size() && in[at] == '\\' && in[at + 1] == 'u') {
                    unsigned low = 0;
                    size_t save = at;
                    at += 2;
                    bool ok = true;
                    for (int i = 0; i < 4; ++i) {
                        char h = in[at++];
                        low <<= 4;
                        if (h >= '0' && h <= '9') low |= unsigned(h - '0');
                        else if (h >= 'a' && h <= 'f') low |= unsigned(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') low |= unsigned(h - 'A' + 10);
                        else { ok = false; break; }
                    }
                    if (ok && low >= 0xDC00 && low <= 0xDFFF)
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                    else
                        at = save;
                }
                appendUtf8(out, cp);
                break;
            }
            default: return false;
            }
        }
        return false;
    }

    bool parse(Node& out) {
        skip();
        if (at >= in.size()) return false;
        char c = in[at];
        if (c == '{') {
            ++at;
            out.kind = Node::Kind::Object;
            skip();
            if (at < in.size() && in[at] == '}') { ++at; return true; }
            for (;;) {
                skip();
                std::string key;
                if (!parseString(key)) return false;
                skip();
                if (at >= in.size() || in[at] != ':') return false;
                ++at;
                Node value;
                if (!parse(value)) return false;
                out.fields.emplace_back(std::move(key), std::move(value));
                skip();
                if (at < in.size() && in[at] == ',') { ++at; continue; }
                if (at < in.size() && in[at] == '}') { ++at; return true; }
                return false;
            }
        }
        if (c == '[') {
            ++at;
            out.kind = Node::Kind::Array;
            skip();
            if (at < in.size() && in[at] == ']') { ++at; return true; }
            for (;;) {
                Node value;
                if (!parse(value)) return false;
                out.items.push_back(std::move(value));
                skip();
                if (at < in.size() && in[at] == ',') { ++at; continue; }
                if (at < in.size() && in[at] == ']') { ++at; return true; }
                return false;
            }
        }
        if (c == '"') {
            out.kind = Node::Kind::String;
            return parseString(out.text);
        }
        if (literal("true")) { out.kind = Node::Kind::Bool; out.boolean = true; return true; }
        if (literal("false")) { out.kind = Node::Kind::Bool; out.boolean = false; return true; }
        if (literal("null")) { out.kind = Node::Kind::Null; return true; }
        {
            size_t start = at;
            if (at < in.size() && (in[at] == '-' || in[at] == '+')) ++at;
            while (at < in.size() && ((in[at] >= '0' && in[at] <= '9') || in[at] == '.' || in[at] == 'e' ||
                                      in[at] == 'E' || in[at] == '-' || in[at] == '+'))
                ++at;
            if (at == start) return false;
            out.kind = Node::Kind::Number;
            out.number = atof(in.substr(start, at - start).c_str());
            return true;
        }
    }
};

bool parseJson(const std::string& text, Node& out) {
    Parser parser{text};
    if (!parser.parse(out)) return false;
    parser.skip();
    return true;
}

struct Http {
    HINTERNET session{}, connect{}, request{};
};

std::wstring winHttpError(const wchar_t* what) {
    DWORD code = GetLastError();
    wchar_t buffer[256]{};
    swprintf_s(buffer, L"%s failed (WinHTTP %lu)", what, code);
    return buffer;
}

} // namespace

std::string jsonString(const std::wstring& value) {
    std::string out = "\"";
    for (size_t i = 0; i < value.size(); ++i) {
        wchar_t wc = value[i];
        unsigned cp = unsigned(wc);
        if (wc >= 0xD800 && wc <= 0xDBFF && i + 1 < value.size() && value[i + 1] >= 0xDC00 &&
            value[i + 1] <= 0xDFFF) {
            // A real code point, encoded as one four-byte sequence.
            unsigned low = unsigned(value[++i]);
            appendUtf8(out, 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00));
            continue;
        }
        switch (wc) {
        case L'"': out += "\\\""; break;
        case L'\\': out += "\\\\"; break;
        case L'\n': out += "\\n"; break;
        case L'\r': out += "\\r"; break;
        case L'\t': out += "\\t"; break;
        default:
            if (cp < 0x20) {
                char escaped[8]{};
                sprintf_s(escaped, "\\u%04x", cp);
                out += escaped;
            } else if (cp < 0x80) {
                out += char(cp);
            } else {
                // Encode the wide code unit as UTF-8; surrogate pairs pass
                // through as two three-byte sequences, which JSON accepts.
                appendUtf8(out, cp);
            }
        }
    }
    out += '"';
    return out;
}

struct SessionImpl {
    HINTERNET session{};
    HINTERNET connect{};
    HINTERNET websocket{};
    int nextId{};
    int dialogs{};
    std::string partial;
    bool alive{};

    void closeAll() {
        alive = false;
        if (websocket) {
            WinHttpWebSocketClose(websocket, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);
            WinHttpCloseHandle(websocket);
            websocket = nullptr;
        }
        if (connect) { WinHttpCloseHandle(connect); connect = nullptr; }
        if (session) { WinHttpCloseHandle(session); session = nullptr; }
        partial.clear();
    }

    bool sendText(const std::string& text) {
        if (!websocket) return false;
        DWORD sent = WinHttpWebSocketSend(websocket, WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
                                          const_cast<char*>(text.data()), DWORD(text.size()));
        if (sent != ERROR_SUCCESS) {
            alive = false;
            return false;
        }
        return true;
    }

    // One whole message, or false on timeout. Fragments accumulate in partial.
    bool receiveText(std::string& out, int timeoutMs) {
        if (!websocket) return false;
        ULONGLONG deadline = GetTickCount64() + ULONGLONG(timeoutMs);
        for (;;) {
            char buffer[16384];
            DWORD read = 0;
            WINHTTP_WEB_SOCKET_BUFFER_TYPE type{};
            DWORD status = WinHttpWebSocketReceive(websocket, buffer, sizeof(buffer), &read, &type);
            if (status == ERROR_SUCCESS) {
                if (type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) {
                    alive = false;
                    return false;
                }
                if (read) partial.append(buffer, read);
                if (type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) {
                    out.swap(partial);
                    partial.clear();
                    return true;
                }
                continue; // fragment: keep reading
            }
            if (status == ERROR_WINHTTP_TIMEOUT || status == ERROR_WINHTTP_OPERATION_CANCELLED) {
                if (GetTickCount64() >= deadline) return false;
                continue;
            }
            alive = false;
            return false;
        }
    }

    void answerDialog() {
        // The pane asked about leaving the page. Accept: we are closing it.
        const int id = ++nextId;
        std::string body = "{\"id\":" + std::to_string(id) +
                           ",\"method\":\"Page.handleJavaScriptDialog\",\"params\":{\"accept\":true}}";
        sendText(body);
        ++dialogs;
    }

    bool await(int id, Node* result, std::wstring& error, int timeoutMs) {
        ULONGLONG deadline = GetTickCount64() + ULONGLONG(timeoutMs);
        for (;;) {
            if (GetTickCount64() >= deadline) {
                error = L"DevTools call timed out";
                return false;
            }
            std::string message;
            if (!receiveText(message, 400)) {
                if (!alive) {
                    error = L"DevTools connection closed";
                    return false;
                }
                continue;
            }
            Node root;
            if (!parseJson(message, root)) continue;
            const Node* mid = root.find("id");
            if (mid && mid->kind == Node::Kind::Number && int(mid->number) == id) {
                if (const Node* failed = root.find("error")) {
                    const Node* text = failed->find("message");
                    error = text && text->kind == Node::Kind::String
                                ? fromUtf8(text->text)
                                : L"DevTools reported an error";
                    return false;
                }
                if (result) {
                    const Node* value = root.find("result");
                    *result = value ? *value : Node{};
                }
                return true;
            }
            const Node* method = root.find("method");
            if (method && method->kind == Node::Kind::String) {
                if (method->text == "Page.javascriptDialogOpening") answerDialog();
            }
        }
    }

    bool callRaw(const std::string& method, const std::string& params, const std::wstring& sessionId,
                 Node* result, std::wstring& error, int timeoutMs) {
        if (!alive) {
            error = L"DevTools is not connected";
            return false;
        }
        const int id = ++nextId;
        std::string body = "{\"id\":" + std::to_string(id) + ",\"method\":\"" + method + "\"";
        if (!sessionId.empty()) body += ",\"sessionId\":\"" + toUtf8(sessionId) + "\"";
        body += ",\"params\":" + (params.empty() ? std::string("{}") : params) + "}";
        if (!sendText(body)) {
            error = L"DevTools send failed";
            return false;
        }
        return await(id, result, error, timeoutMs);
    }
};

Session::~Session() { close(); }

void Session::close() {
    if (!impl_) return;
    if (impl_->websocket) {
        WinHttpWebSocketClose(impl_->websocket, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);
    }
    impl_->closeAll();
    delete impl_;
    impl_ = nullptr;
}

bool Session::isOpen() const { return impl_ && impl_->alive; }

int Session::dialogsDismissed() const { return impl_ ? impl_->dialogs : 0; }

bool Session::open(int port, std::wstring& error) {
    close();
    auto* impl = new SessionImpl();
    impl_ = impl;

    impl->session = WinHttpOpen(L"EdgeIslandMusic/1.0", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!impl->session) {
        error = winHttpError(L"WinHttpOpen");
        close();
        return false;
    }
    WinHttpSetTimeouts(impl->session, 2000, 3000, 5000, 800);

    // Ask the browser which page target to talk to.
    std::string body;
    {
        HINTERNET connect = WinHttpConnect(impl->session, L"127.0.0.1", WORD(port), 0);
        if (!connect) {
            error = winHttpError(L"WinHttpConnect");
            close();
            return false;
        }
        HINTERNET request = WinHttpOpenRequest(connect, L"GET", L"/json/list", nullptr,
                                              WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
        bool ok = request && WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                                WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                  WinHttpReceiveResponse(request, nullptr);
        if (ok) {
            DWORD available = 0;
            do {
                available = 0;
                if (!WinHttpQueryDataAvailable(request, &available)) break;
                if (!available) break;
                std::string chunk(size_t(available), 0);
                DWORD read = 0;
                if (!WinHttpReadData(request, chunk.data(), available, &read)) break;
                body.append(chunk.data(), read);
            } while (available > 0);
        }
        if (request) WinHttpCloseHandle(request);
        WinHttpCloseHandle(connect);
        if (body.empty()) {
            error = L"Brave's DevTools endpoint did not answer";
            close();
            return false;
        }
    }

    Node root;
    std::string wsPath;
    if (parseJson(body, root) && root.kind == Node::Kind::Array) {
        int bestRank = 0;
        for (const auto& target : root.items) {
            const Node* type = target.find("type");
            const Node* url = target.find("webSocketDebuggerUrl");
            if (!type || type->kind != Node::Kind::String || type->text != "page") continue;
            if (!url || url->kind != Node::Kind::String || url->text.empty()) continue;
            std::string value = url->text;
            size_t scheme = value.find("://");
            size_t slash = scheme == std::string::npos ? std::string::npos : value.find('/', scheme + 3);
            if (slash == std::string::npos) continue;
            std::string path = value.substr(slash);
            const Node* page = target.find("url");
            if (!page || page->kind != Node::Kind::String) continue;
            const auto& address = page->text;
            const bool music = address.starts_with("https://music.youtube.com/");
            const bool youtube = address.starts_with("https://www.youtube.com/");
            // A background playlist tab can linger in /json/list briefly
            // after closeTarget. Prefer the durable player as the connection
            // for the next read, even if that tab appears first.
            const bool library = address.starts_with("https://music.youtube.com/library/playlists") ||
                                 address.starts_with("https://www.youtube.com/feed/playlists") ||
                                 address.starts_with("https://music.youtube.com/playlist?") ||
                                 address.starts_with("https://www.youtube.com/playlist?");
            const int rank = library ? 1 : address == "about:blank" ? 2 :
                             address.starts_with("https://accounts.google.com/") ? 3 :
                             music || youtube ? 4 : 0;
            if (rank > bestRank) { bestRank = rank; wsPath = path; }
        }
    }
    if (wsPath.empty()) {
        error = L"No page target in Brave";
        close();
        return false;
    }

    impl->connect = WinHttpConnect(impl->session, L"127.0.0.1", WORD(port), 0);
    if (!impl->connect) {
        error = winHttpError(L"WinHttpConnect");
        close();
        return false;
    }
    std::wstring widePath = fromUtf8(wsPath);
    HINTERNET request = WinHttpOpenRequest(impl->connect, L"GET", widePath.c_str(), nullptr,
                                          WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
    if (!request) {
        error = winHttpError(L"WinHttpOpenRequest");
        close();
        return false;
    }
    WinHttpSetOption(request, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0);
    bool upgraded = WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA,
                                       0, 0, 0) &&
                    WinHttpReceiveResponse(request, nullptr);
    if (upgraded) {
        impl->websocket = WinHttpWebSocketCompleteUpgrade(request, 0);
        upgraded = impl->websocket != nullptr;
    }
    WinHttpCloseHandle(request);
    if (!upgraded) {
        error = L"Could not attach to Brave's DevTools socket";
        close();
        return false;
    }
    impl->alive = true;
    return true;
}

bool Session::call(const std::wstring& method, const std::wstring& params, std::string* resultJson,
                   std::wstring& error, int timeoutMs) {
    if (!impl_ || !impl_->alive) {
        error = L"DevTools is not connected";
        return false;
    }
    Node result;
    if (!impl_->callRaw(toUtf8(method), toUtf8(params), L"", &result, error, timeoutMs)) return false;
    if (resultJson) {
        // Callers only need small scalar fields; re-serialize is not available,
        // so expose the raw object through a stable JSON rendering.
        std::string out = "{";
        bool first = true;
        for (const auto& field : result.fields) {
            if (!first) out += ',';
            first = false;
            out += jsonString(fromUtf8(field.first)) + ":";
            switch (field.second.kind) {
            case Node::Kind::String: out += jsonString(fromUtf8(field.second.text)); break;
            case Node::Kind::Number: {
                char number[64]{};
                sprintf_s(number, "%.17g", field.second.number);
                out += number;
                break;
            }
            case Node::Kind::Bool: out += field.second.boolean ? "true" : "false"; break;
            case Node::Kind::Null: out += "null"; break;
            default: out += "null"; break; // nested objects are never needed here
            }
        }
        out += '}';
        *resultJson = out;
    }
    return true;
}

bool Session::evaluate(const std::wstring& expression, std::wstring* text, std::wstring& error,
                       int timeoutMs) {
    if (!impl_ || !impl_->alive) {
        error = L"DevTools is not connected";
        return false;
    }
    std::string params = "{\"expression\":" + jsonString(expression) +
                         ",\"returnByValue\":true,\"awaitPromise\":true,\"userGesture\":true}";
    Node result;
    if (!impl_->callRaw("Runtime.evaluate", params, L"", &result, error, timeoutMs)) return false;
    if (const Node* details = result.find("exceptionDetails")) {
        (void)details;
        error = L"Page script raised";
        return false;
    }
    const Node* inner = result.find("result");
    if (!inner) {
        error = L"DevTools returned no value";
        return false;
    }
    const Node* value = inner->find("value");
    if (!value) {
        if (text) text->clear();
        return true;
    }
    if (value->kind == Node::Kind::String) {
        if (text) *text = fromUtf8(value->text);
        return true;
    }
    if (value->kind == Node::Kind::Bool) {
        if (text) *text = value->boolean ? L"true" : L"false";
        return true;
    }
    if (value->kind == Node::Kind::Number) {
        wchar_t buffer[64]{};
        swprintf_s(buffer, L"%.0f", value->number);
        if (text) *text = buffer;
        return true;
    }
    if (text) text->clear();
    return true;
}

bool Session::evaluateQuiet(const std::wstring& expression, std::wstring* text, std::wstring& error,
                            int timeoutMs) {
    if (!impl_ || !impl_->alive) {
        error = L"DevTools is not connected";
        return false;
    }
    std::string params = "{\"expression\":" + jsonString(expression) +
                         ",\"returnByValue\":true,\"awaitPromise\":true,\"userGesture\":false}";
    Node result;
    if (!impl_->callRaw("Runtime.evaluate", params, L"", &result, error, timeoutMs)) return false;
    if (const Node* details = result.find("exceptionDetails")) {
        (void)details;
        error = L"Page script raised";
        return false;
    }
    const Node* inner = result.find("result");
    if (!inner) return true;
    const Node* value = inner->find("value");
    if (value && value->kind == Node::Kind::String && text) *text = fromUtf8(value->text);
    else if (text) text->clear();
    return true;
}

bool Session::navigate(const std::wstring& url, std::wstring& error, int timeoutMs) {
    if (!impl_ || !impl_->alive) {
        error = L"DevTools is not connected";
        return false;
    }
    Node ignored;
    std::wstring scratch;
    impl_->callRaw("Page.enable", "{}", L"", &ignored, scratch, 3000);
    std::string params = "{\"url\":" + jsonString(url) + "}";
    if (impl_->callRaw("Page.navigate", params, L"", &ignored, error, timeoutMs)) return true;
    // A navigation can still report "frame was detached"; the dialog we may have
    // accepted means the page is going away, which is what was asked for.
    if (impl_->dialogs > 0) {
        error.clear();
        return true;
    }
    return false;
}

bool Session::newTarget(const std::wstring& url, std::wstring& targetId, std::wstring& error, bool hidden) {
    if (!impl_ || !impl_->alive) {
        error = L"DevTools is not connected";
        return false;
    }
    // Target domain works on a page connection in flat mode.
    std::string params = "{\"url\":" + jsonString(url) + (hidden ? ",\"background\":true,\"hidden\":true}" : ",\"background\":true}");
    Node result;
    if (!impl_->callRaw("Target.createTarget", params, L"", &result, error, 8000)) return false;
    const Node* id = result.find("targetId");
    if (!id || id->kind != Node::Kind::String) {
        error = L"Brave did not return a target id";
        return false;
    }
    targetId = fromUtf8(id->text);
    return true;
}

bool Session::attach(const std::wstring& targetId, std::wstring& sessionId, std::wstring& error) {
    if (!impl_ || !impl_->alive) {
        error = L"DevTools is not connected";
        return false;
    }
    std::string params = "{\"targetId\":" + jsonString(targetId) + ",\"flatten\":true}";
    Node result;
    if (!impl_->callRaw("Target.attachToTarget", params, L"", &result, error, 8000)) return false;
    const Node* id = result.find("sessionId");
    if (!id || id->kind != Node::Kind::String) {
        error = L"Brave did not attach to the page";
        return false;
    }
    sessionId = fromUtf8(id->text);
    return true;
}

bool Session::evaluateIn(const std::wstring& sessionId, const std::wstring& expression,
                         std::wstring* text, std::wstring& error, int timeoutMs) {
    if (!impl_ || !impl_->alive) {
        error = L"DevTools is not connected";
        return false;
    }
    std::string params = "{\"expression\":" + jsonString(expression) +
                         ",\"returnByValue\":true,\"awaitPromise\":true,\"userGesture\":true}";
    Node result;
    if (!impl_->callRaw("Runtime.evaluate", params, sessionId, &result, error, timeoutMs)) return false;
    const Node* inner = result.find("result");
    if (!inner) {
        if (text) text->clear();
        return true;
    }
    const Node* value = inner->find("value");
    if (value && value->kind == Node::Kind::String && text) *text = fromUtf8(value->text);
    else if (text) text->clear();
    return true;
}

bool Session::callIn(const std::wstring& sessionId, const std::wstring& method, const std::wstring& params,
                     std::wstring& error, int timeoutMs) {
    if (!impl_ || !impl_->alive) {
        error = L"DevTools is not connected";
        return false;
    }
    Node result;
    return impl_->callRaw(toUtf8(method), toUtf8(params), sessionId, &result, error, timeoutMs);
}

std::vector<std::wstring> Session::pageTargets() {
    std::vector<std::wstring> out;
    if (!impl_ || !impl_->alive) return out;
    Node result;
    std::wstring error;
    if (!impl_->callRaw("Target.getTargets", "{}", L"", &result, error, 5000)) return out;
    const Node* list = result.find("targetInfos");
    if (!list || list->kind != Node::Kind::Array) return out;
    for (const auto& target : list->items) {
        const Node* type = target.find("type");
        if (!type || type->kind != Node::Kind::String || type->text != "page") continue;
        const Node* url = target.find("url");
        out.push_back(url && url->kind == Node::Kind::String ? fromUtf8(url->text) : std::wstring());
    }
    return out;
}

// Only the dedicated player browser is connected here. Leave its playback,
// sign-in and library targets alone.
void Session::dismissInspector() {
    if (!impl_ || !impl_->alive) return;
    Node result;
    std::wstring error;
    if (!impl_->callRaw("Target.getTargets", "{}", L"", &result, error, 1000)) return;
    const Node* list = result.find("targetInfos");
    if (!list || list->kind != Node::Kind::Array) return;
    for (const auto& target : list->items) {
        const auto* url = target.find("url");
        const auto* id = target.find("targetId");
        if (url && url->text.starts_with("devtools://devtools/") && id && !id->text.empty())
            closeTarget(fromUtf8(id->text));
    }
}

bool Session::bringToFront() {
    std::wstring error;
    return call(L"Page.bringToFront", L"{}", nullptr, error, 1000);
}

bool Session::closeTarget(const std::wstring& targetId) {
    if (!impl_ || !impl_->alive) return false;
    std::string params = "{\"targetId\":" + jsonString(targetId) + "}";
    Node ignored;
    std::wstring scratch;
    return impl_->callRaw("Target.closeTarget", params, L"", &ignored, scratch, 4000);
}

} // namespace cdp
} // namespace music
