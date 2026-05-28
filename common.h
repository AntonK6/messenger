#pragma once

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>

#include <atomic>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "Ws2_32.lib")
#pragma comment(lib, "Iphlpapi.lib")

using std::string;

inline HINSTANCE gInst;
static const UINT WM_NETMSG = WM_APP + 1;
static const UINT WM_SERVER_LOG = WM_APP + 2;
static const UINT WM_SEND_NOW = WM_APP + 3;
static const char* kKey = "messenger-demo-key";
#ifndef EM_SETCUEBANNER
#define EM_SETCUEBANNER 0x1501
#endif

// Общие функции для сервера и клиента: кодировка, простой протокол, логирование и Win32-хелперы.

static std::wstring widen(const string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring r(n ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, r.data(), n);
    return r;
}

static string narrow(const std::wstring& s) {
    int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, nullptr, 0, nullptr, nullptr);
    string r(n ? n - 1 : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, r.data(), n, nullptr, nullptr);
    return r;
}

static string nowText() {
    std::time_t t = std::time(nullptr);
    std::tm tm{};
    localtime_s(&tm, &t);
    char buf[32]{};
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm);
    return buf;
}

static void appendFile(const string& path, const string& line) {
    std::ofstream f(path, std::ios::app | std::ios::binary);
    f << line << "\r\n";
}

static string escSql(const string& s) {
    string r;
    for (char c : s) {
        r += c;
        if (c == '\'') r += c;
    }
    return r;
}

class SqliteLog {
    using sqlite3 = struct sqlite3;
    using open_fn = int(__cdecl*)(const char*, sqlite3**);
    using close_fn = int(__cdecl*)(sqlite3*);
    using exec_fn = int(__cdecl*)(sqlite3*, const char*, int(*)(void*, int, char**, char**), void*, char**);

    HMODULE dll{};
    sqlite3* db{};
    open_fn pOpen{};
    close_fn pClose{};
    exec_fn pExec{};
    string fallback;
    std::mutex mtx;

public:
    // Пытаемся писать события в SQLite; если sqlite3.dll нет рядом, используем обычный текстовый лог.
    bool open(const string& dbPath, const string& fallbackPath) {
        fallback = fallbackPath;
        dll = LoadLibraryW(L"sqlite3.dll");
        if (!dll) {
            appendFile(fallback, nowText() + " SQLite: sqlite3.dll not found, using text log fallback");
            return false;
        }
        pOpen = reinterpret_cast<open_fn>(GetProcAddress(dll, "sqlite3_open"));
        pClose = reinterpret_cast<close_fn>(GetProcAddress(dll, "sqlite3_close"));
        pExec = reinterpret_cast<exec_fn>(GetProcAddress(dll, "sqlite3_exec"));
        if (!pOpen || !pClose || !pExec || pOpen(dbPath.c_str(), &db) != 0) {
            appendFile(fallback, nowText() + " SQLite: open failed, using text log fallback");
            return false;
        }
        exec("CREATE TABLE IF NOT EXISTS events(id INTEGER PRIMARY KEY AUTOINCREMENT, ts TEXT, kind TEXT, body TEXT);");
        exec("CREATE TABLE IF NOT EXISTS messages(id INTEGER PRIMARY KEY AUTOINCREMENT, ts TEXT, chat TEXT, sender TEXT, body TEXT, reply_to INTEGER, forward_from TEXT);");
        return true;
    }

    ~SqliteLog() {
        if (db && pClose) pClose(db);
        if (dll) FreeLibrary(dll);
    }

    void exec(const string& sql) {
        std::lock_guard<std::mutex> lock(mtx);
        if (db && pExec) pExec(db, sql.c_str(), nullptr, nullptr, nullptr);
    }

    void event(const string& kind, const string& body) {
        appendFile(fallback, nowText() + " [" + kind + "] " + body);
        if (db) exec("INSERT INTO events(ts,kind,body) VALUES('" + nowText() + "','" + escSql(kind) + "','" + escSql(body) + "');");
    }

    void message(const string& chat, const string& sender, const string& body, int reply, const string& forward) {
        appendFile(fallback, nowText() + " [MSG] " + chat + " " + sender + ": " + body);
        if (db) exec("INSERT INTO messages(ts,chat,sender,body,reply_to,forward_from) VALUES('" + nowText() + "','" + escSql(chat) + "','" + escSql(sender) + "','" + escSql(body) + "'," + std::to_string(reply) + ",'" + escSql(forward) + "');");
    }
};

// Данные по сети передаются строками. Перед отправкой строка XOR-ится ключом и переводится в HEX,
// чтобы в TCP-потоке не было служебных символов. Это учебное шифрование, не защита уровня TLS.
static string hexEncode(const string& s) {
    static const char* h = "0123456789ABCDEF";
    string out;
    out.reserve(s.size() * 2);
    for (unsigned char c : s) {
        out.push_back(h[c >> 4]);
        out.push_back(h[c & 15]);
    }
    return out;
}

static int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return 0;
}

static string hexDecode(const string& s) {
    string out;
    for (size_t i = 0; i + 1 < s.size(); i += 2) out.push_back(char((hexVal(s[i]) << 4) | hexVal(s[i + 1])));
    return out;
}

static string cryptPayload(const string& in) {
    string out = in;
    for (size_t i = 0; i < out.size(); ++i) out[i] ^= kKey[i % strlen(kKey)];
    return out;
}

// Отправляет одну логическую строку протокола. Символ '\n' является границей пакета.
static bool sendLine(SOCKET s, const string& plain) {
    string wire = hexEncode(cryptPayload(plain)) + "\n";
    const char* p = wire.data();
    int left = (int)wire.size();
    while (left > 0) {
        int n = send(s, p, left, 0);
        if (n <= 0) return false;
        p += n;
        left -= n;
    }
    return true;
}

// Читает одну строку протокола, затем расшифровывает и декодирует её обратно в обычный текст.
static bool recvLine(SOCKET s, string& plain) {
    string line;
    char c = 0;
    while (true) {
        int n = recv(s, &c, 1, 0);
        if (n <= 0) return false;
        if (c == '\n') break;
        if (c != '\r') line.push_back(c);
        if (line.size() > 65536) return false;
    }
    plain = cryptPayload(hexDecode(line));
    return true;
}

static std::vector<string> split(const string& s, char sep) {
    std::vector<string> v;
    size_t start = 0;
    while (true) {
        size_t pos = s.find(sep, start);
        if (pos == string::npos) {
            v.push_back(s.substr(start));
            break;
        }
        v.push_back(s.substr(start, pos - start));
        start = pos + 1;
    }
    return v;
}

static string join(const std::vector<string>& v, char sep) {
    string out;
    for (size_t i = 0; i < v.size(); ++i) {
        if (i) out.push_back(sep);
        out += v[i];
    }
    return out;
}

static string fieldEncode(const string& s) {
    return hexEncode(cryptPayload(s));
}

static string fieldDecode(const string& s) {
    return cryptPayload(hexDecode(s));
}

// Пароли не хранятся открытым текстом: сохраняется только простой хеш.
static string passwordHash(const string& s) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ull;
    }
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%016llX", (unsigned long long)h);
    return buf;
}

static bool containsName(const std::vector<string>& list, const string& value) {
    return std::find(list.begin(), list.end(), value) != list.end();
}

static void addUnique(std::vector<string>& list, const string& value) {
    if (!value.empty() && !containsName(list, value)) list.push_back(value);
}

static void removeValue(std::vector<string>& list, const string& value) {
    list.erase(std::remove(list.begin(), list.end(), value), list.end());
}

static string directChatName(const string& a, const string& b) {
    return a < b ? "@dm:" + a + "~" + b : "@dm:" + b + "~" + a;
}

static std::vector<string> localIPv4Addresses() {
    std::vector<string> result;
    ULONG size = 15 * 1024;
    std::vector<unsigned char> buffer(size);
    IP_ADAPTER_ADDRESSES* adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
    ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;

    DWORD rc = GetAdaptersAddresses(AF_INET, flags, nullptr, adapters, &size);
    if (rc == ERROR_BUFFER_OVERFLOW) {
        buffer.resize(size);
        adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
        rc = GetAdaptersAddresses(AF_INET, flags, nullptr, adapters, &size);
    }
    if (rc != NO_ERROR) return result;

    for (auto* adapter = adapters; adapter; adapter = adapter->Next) {
        if (adapter->OperStatus != IfOperStatusUp || adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        for (auto* addr = adapter->FirstUnicastAddress; addr; addr = addr->Next) {
            auto* sa = reinterpret_cast<sockaddr_in*>(addr->Address.lpSockaddr);
            char text[INET_ADDRSTRLEN]{};
            if (sa && inet_ntop(AF_INET, &sa->sin_addr, text, sizeof(text))) {
                string ip = text;
                if (ip.rfind("169.254.", 0) != 0 && ip != "127.0.0.1") result.push_back(ip);
            }
        }
    }
    if (result.empty()) result.push_back("127.0.0.1");
    return result;
}

static void setText(HWND h, const string& s) { SetWindowTextW(h, widen(s).c_str()); }
static string getText(HWND h) {
    int n = GetWindowTextLengthW(h);
    std::wstring w(n + 1, L'\0');
    GetWindowTextW(h, w.data(), n + 1);
    w.resize(n);
    return narrow(w);
}

struct ClientInfo {
    SOCKET sock{};
    string name;
    std::vector<string> chats;
};
