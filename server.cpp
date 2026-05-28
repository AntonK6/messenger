#include "common.h"
#include "apps.h"

// Серверное окно и TCP-хаб: авторизация, состояние чатов, участники и рассылка сообщений.
class ServerApp {
    struct StoredMessage {
        int id{};
        string chat;
        string sender;
        string body;
        int replyTo{};
        string forwardFrom;
    };

    struct UserRecord {
        string password;
        std::vector<string> chats;
    };

    struct ChatRecord {
        string name;
        bool isPrivate{};
        bool isDirect{};
        string password;
        string owner;
        std::vector<string> members;
        std::vector<StoredMessage> messages;
    };

    HWND wnd{}, logBox{}, portEdit{}, startBtn{}, stopBtn{};
    SOCKET listenSock = INVALID_SOCKET;
    std::atomic<bool> running{ false };
    std::atomic<int> nextMessageId{ 1 };
    std::thread acceptThread;
    std::mutex clientsMtx;
    std::map<SOCKET, ClientInfo> clients;
    std::mutex dataMtx;
    std::map<string, UserRecord> users;
    std::map<string, ChatRecord> chats;
    SqliteLog db;
    const string statePath = "server_state.txt";

public:
    void create() {
        WNDCLASSW wc{};
        wc.lpfnWndProc = proc;
        wc.hInstance = gInst;
        wc.lpszClassName = L"MessengerServerWindow";
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        RegisterClassW(&wc);
        wnd = CreateWindowW(wc.lpszClassName, L"Messenger Server", WS_OVERLAPPEDWINDOW,
            CW_USEDEFAULT, CW_USEDEFAULT, 760, 520, nullptr, nullptr, gInst, this);
        ShowWindow(wnd, SW_SHOW);
        db.open("server_messages.db", "server.log");
        loadState();
        log("server window opened");
    }

    static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
        ServerApp* self = reinterpret_cast<ServerApp*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (m == WM_NCCREATE) {
            self = reinterpret_cast<ServerApp*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
            SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            self->wnd = h;
        }
        if (!self) return DefWindowProcW(h, m, w, l);
        return self->handle(m, w, l);
    }

    LRESULT handle(UINT m, WPARAM w, LPARAM l) {
        switch (m) {
        case WM_CREATE:
            CreateWindowW(L"STATIC", L"Port:", WS_CHILD | WS_VISIBLE, 12, 14, 40, 22, wnd, nullptr, gInst, nullptr);
            portEdit = CreateWindowW(L"EDIT", L"5555", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL, 58, 10, 80, 24, wnd, nullptr, gInst, nullptr);
            startBtn = CreateWindowW(L"BUTTON", L"Start", WS_CHILD | WS_VISIBLE, 150, 9, 90, 26, wnd, (HMENU)1, gInst, nullptr);
            stopBtn = CreateWindowW(L"BUTTON", L"Stop", WS_CHILD | WS_VISIBLE, 250, 9, 90, 26, wnd, (HMENU)2, gInst, nullptr);
            logBox = CreateWindowW(L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_MULTILINE | ES_READONLY | WS_VSCROLL,
                12, 48, 720, 420, wnd, nullptr, gInst, nullptr);
            break;
        case WM_COMMAND:
            if (LOWORD(w) == 1) start();
            if (LOWORD(w) == 2) stop();
            break;
        case WM_SERVER_LOG:
            addLog(*reinterpret_cast<string*>(l));
            delete reinterpret_cast<string*>(l);
            break;
        case WM_DESTROY:
            stop();
            PostQuitMessage(0);
            break;
        }
        return DefWindowProcW(wnd, m, w, l);
    }

    void log(const string& s) {
        db.event("server", s);
        if (wnd) PostMessageW(wnd, WM_SERVER_LOG, 0, reinterpret_cast<LPARAM>(new string(nowText() + " " + s)));
    }

    void addLog(const string& s) {
        int len = GetWindowTextLengthW(logBox);
        SendMessageW(logBox, EM_SETSEL, len, len);
        SendMessageW(logBox, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(widen(s + "\r\n").c_str()));
    }

    void start() {
        // Сервер слушает все сетевые интерфейсы компьютера, поэтому к нему можно подключаться по LAN/VPN IP.
        if (running) return;
        int port = std::atoi(getText(portEdit).c_str());
        listenSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = htons((u_short)port);
        if (bind(listenSock, (sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR || listen(listenSock, SOMAXCONN) == SOCKET_ERROR) {
            log("failed to bind/listen on port " + std::to_string(port));
            closesocket(listenSock);
            listenSock = INVALID_SOCKET;
            return;
        }
        running = true;
        acceptThread = std::thread([this] { acceptLoop(); });
        log("server started on port " + std::to_string(port));
        for (const auto& ip : localIPv4Addresses()) {
            log("clients can connect to " + ip + ":" + std::to_string(port));
        }
    }

    void stop() {
        if (!running) return;
        running = false;
        if (listenSock != INVALID_SOCKET) {
            closesocket(listenSock);
            listenSock = INVALID_SOCKET;
        }
        {
            std::lock_guard<std::mutex> lock(clientsMtx);
            for (auto& kv : clients) closesocket(kv.first);
            clients.clear();
        }
        if (acceptThread.joinable()) acceptThread.join();
        log("server stopped");
    }

    void acceptLoop() {
        while (running) {
            SOCKET s = accept(listenSock, nullptr, nullptr);
            if (s == INVALID_SOCKET) continue;
            {
                std::lock_guard<std::mutex> lock(clientsMtx);
                clients[s] = ClientInfo{ s, "unknown", {} };
            }
            log("client connected");
            std::thread(&ServerApp::clientLoop, this, s).detach();
        }
    }

    void broadcast(const string& chat, const string& packet, SOCKET except = INVALID_SOCKET) {
        std::lock_guard<std::mutex> lock(clientsMtx);
        for (auto& kv : clients) {
            if (kv.first == except) continue;
            auto& c = kv.second;
            if (std::find(c.chats.begin(), c.chats.end(), chat) != c.chats.end()) sendLine(c.sock, packet);
        }
    }

    void sendToUser(const string& user, const string& packet) {
        std::lock_guard<std::mutex> lock(clientsMtx);
        for (auto& kv : clients) {
            if (kv.second.name == user) sendLine(kv.first, packet);
        }
    }

    void addOnlineMemberChat(const string& user, const string& chat) {
        std::lock_guard<std::mutex> lock(clientsMtx);
        for (auto& kv : clients) if (kv.second.name == user) addUnique(kv.second.chats, chat);
    }

    void replaceOnlineChat(const string& oldName, const string& newName) {
        std::lock_guard<std::mutex> lock(clientsMtx);
        for (auto& kv : clients) {
            for (auto& chat : kv.second.chats) if (chat == oldName) chat = newName;
        }
    }

    void removeOnlineChat(const string& chat) {
        std::lock_guard<std::mutex> lock(clientsMtx);
        for (auto& kv : clients) removeValue(kv.second.chats, chat);
    }

    void removeOnlineChatExcept(const string& chat, const string& keepUser) {
        std::lock_guard<std::mutex> lock(clientsMtx);
        for (auto& kv : clients) {
            if (kv.second.name != keepUser) removeValue(kv.second.chats, chat);
        }
    }

    void removeOnlineUserChat(const string& user, const string& chat) {
        std::lock_guard<std::mutex> lock(clientsMtx);
        for (auto& kv : clients) {
            if (kv.second.name == user) removeValue(kv.second.chats, chat);
        }
    }

    void loadState() {
        // При старте восстанавливаем пользователей, чаты и историю сообщений из server_state.txt.
        std::lock_guard<std::mutex> lock(dataMtx);
        users.clear();
        chats.clear();
        std::ifstream f(statePath, std::ios::binary);
        string line;
        int maxId = 0;
        while (std::getline(f, line)) {
            auto p = split(line, '|');
            if (p.empty()) continue;
            if (p[0] == "USER" && p.size() >= 4) {
                string name = fieldDecode(p[1]);
                users[name].password = p[2];
                for (auto& e : split(p[3], ',')) addUnique(users[name].chats, fieldDecode(e));
            } else if (p[0] == "CHAT" && p.size() >= 7) {
                ChatRecord c;
                c.name = fieldDecode(p[1]);
                c.isPrivate = p[2] == "1";
                c.isDirect = p[3] == "1";
                c.password = p[4];
                c.owner = fieldDecode(p[5]);
                for (auto& e : split(p[6], ',')) addUnique(c.members, fieldDecode(e));
                chats[c.name] = c;
            } else if (p[0] == "MESSAGE" && p.size() >= 7) {
                StoredMessage m;
                m.id = std::atoi(p[1].c_str());
                m.chat = fieldDecode(p[2]);
                m.sender = fieldDecode(p[3]);
                m.replyTo = std::atoi(p[4].c_str());
                m.body = fieldDecode(p[5]);
                m.forwardFrom = fieldDecode(p[6]);
                if (m.id > maxId) maxId = m.id;
                chats[m.chat].name = m.chat;
                chats[m.chat].messages.push_back(m);
            }
        }
        nextMessageId = maxId + 1;
    }

    void saveStateLocked() {
        // Сохраняем состояние в текстовом формате. Метод вызывается только когда dataMtx уже захвачен.
        std::ofstream f(statePath, std::ios::binary | std::ios::trunc);
        for (const auto& kv : users) {
            std::vector<string> encChats;
            for (const auto& chat : kv.second.chats) encChats.push_back(fieldEncode(chat));
            f << "USER|" << fieldEncode(kv.first) << "|" << kv.second.password << "|" << join(encChats, ',') << "\n";
        }
        for (const auto& kv : chats) {
            const auto& c = kv.second;
            std::vector<string> encMembers;
            for (const auto& member : c.members) encMembers.push_back(fieldEncode(member));
            f << "CHAT|" << fieldEncode(c.name) << "|" << (c.isPrivate ? "1" : "0") << "|" << (c.isDirect ? "1" : "0")
                << "|" << c.password << "|" << fieldEncode(c.owner) << "|" << join(encMembers, ',') << "\n";
        }
        for (const auto& kv : chats) {
            for (const auto& m : kv.second.messages) {
                f << "MESSAGE|" << m.id << "|" << fieldEncode(m.chat) << "|" << fieldEncode(m.sender) << "|"
                    << m.replyTo << "|" << fieldEncode(m.body) << "|" << fieldEncode(m.forwardFrom) << "\n";
            }
        }
    }

    string packetFor(const StoredMessage& m) {
        return "MSG|" + m.chat + "|" + m.sender + "|" + std::to_string(m.id) + "|" + std::to_string(m.replyTo) + "|" + m.body + "|" + m.forwardFrom;
    }

    bool isMemberLocked(const string& user, const string& chat) {
        auto it = chats.find(chat);
        return it != chats.end() && containsName(it->second.members, user);
    }

    bool isOwnerLocked(const string& user, const string& chat) {
        auto it = chats.find(chat);
        return it != chats.end() && it->second.owner == user && !it->second.isDirect;
    }

    string joinedPacketLocked(const string& user, const string& chat) {
        auto it = chats.find(chat);
        string priv = (it != chats.end() && it->second.isPrivate) ? "1" : "0";
        return "CHAT_JOINED|" + chat + "|" + (isOwnerLocked(user, chat) ? "1" : "0") + "|" + priv;
    }

    void attachClientToChats(SOCKET s, const string& user, const std::vector<string>& joined) {
        std::lock_guard<std::mutex> lock(clientsMtx);
        auto it = clients.find(s);
        if (it == clients.end()) return;
        it->second.name = user;
        it->second.chats = joined;
    }

    void sendHistory(SOCKET s, const string& chat) {
        std::vector<StoredMessage> history;
        {
            std::lock_guard<std::mutex> lock(dataMtx);
            auto it = chats.find(chat);
            if (it != chats.end()) history = it->second.messages;
        }
        for (const auto& m : history) sendLine(s, packetFor(m));
    }

    void clientLoop(SOCKET s) {
        string line;
        while (running && recvLine(s, line)) {
            auto parts = split(line, '|');
            if (parts.empty()) continue;
            // Команды авторизации привязывают имя пользователя к текущему сокету.
            if (parts[0] == "REGISTER" && parts.size() >= 3) {
                string user = parts[1], pass = parts[2];
                if (user.empty() || pass.empty() || user.find('@') != string::npos) {
                    sendLine(s, "ERR|bad user name or password");
                    continue;
                }
                {
                    std::lock_guard<std::mutex> lock(dataMtx);
                    if (users.count(user)) {
                        sendLine(s, "ERR|user already exists");
                        continue;
                    }
                    users[user].password = passwordHash(pass);
                    saveStateLocked();
                }
                attachClientToChats(s, user, {});
                sendLine(s, "AUTHOK|registered");
                log("registered user: " + user);
            } else if (parts[0] == "LOGIN" && parts.size() >= 3) {
                string user = parts[1], pass = parts[2];
                std::vector<string> joined;
                {
                    std::lock_guard<std::mutex> lock(dataMtx);
                    auto it = users.find(user);
                    if (it == users.end() || it->second.password != passwordHash(pass)) {
                        sendLine(s, "ERR|wrong login or password");
                        continue;
                    }
                    joined = it->second.chats;
                }
                attachClientToChats(s, user, joined);
                sendLine(s, "AUTHOK|" + user);
                for (const auto& chat : joined) {
                    string joinedPacket;
                    {
                        std::lock_guard<std::mutex> lock(dataMtx);
                        if (!isMemberLocked(user, chat)) continue;
                        joinedPacket = joinedPacketLocked(user, chat);
                    }
                    sendLine(s, joinedPacket);
                    sendHistory(s, chat);
                }
                log("login: " + user);
            } else if (parts[0] == "CREATE" && parts.size() >= 4) {
                // Команды групповых чатов меняют состав участников и сохраняют историю.
                string chat = parts[1], pass = parts[3], user;
                bool priv = parts[2] == "1";
                StoredMessage createMsg;
                {
                    std::lock_guard<std::mutex> lock(clientsMtx);
                    user = clients[s].name;
                }
                if (user == "unknown" || chat.empty() || chat[0] == '@') {
                    sendLine(s, "ERR|login first and enter a valid chat name");
                    continue;
                }
                if (priv && pass.size() < 5) {
                    sendLine(s, "ERR|private chat password must be at least 5 chars");
                    continue;
                }
                {
                    std::lock_guard<std::mutex> lock(dataMtx);
                    if (chats.count(chat)) {
                        sendLine(s, "ERR|chat already exists");
                        continue;
                    }
                    ChatRecord c;
                    c.name = chat;
                    c.isPrivate = priv;
                    c.password = priv ? passwordHash(pass) : "";
                    c.owner = user;
                    c.members.push_back(user);
                    createMsg = StoredMessage{ nextMessageId++, chat, "", "chat created by " + user, 0, "" };
                    c.messages.push_back(createMsg);
                    chats[chat] = c;
                    addUnique(users[user].chats, chat);
                    saveStateLocked();
                }
                {
                    std::lock_guard<std::mutex> lock(clientsMtx);
                    addUnique(clients[s].chats, chat);
                }
                sendLine(s, "CHAT_JOINED|" + chat + "|1|" + (priv ? "1" : "0"));
                sendLine(s, packetFor(createMsg));
                sendLine(s, "INFO|created chat");
                db.message(chat, "", createMsg.body, 0, "");
                log(user + " created chat " + chat);
            } else if (parts[0] == "JOIN" && parts.size() >= 3) {
                string chat = parts[1], pass = parts[2], user;
                StoredMessage joinMsg;
                bool joinedNow = false;
                {
                    std::lock_guard<std::mutex> lock(clientsMtx);
                    user = clients[s].name;
                }
                if (user == "unknown") {
                    sendLine(s, "ERR|login first");
                    continue;
                }
                bool ok = false;
                bool joinedPrivate = false;
                {
                    std::lock_guard<std::mutex> lock(dataMtx);
                    auto it = chats.find(chat);
                    if (it != chats.end() && !it->second.isDirect) {
                        if (containsName(it->second.members, user)) {
                            sendLine(s, "INFO|you are already in this chat");
                            continue;
                        }
                        joinedPrivate = it->second.isPrivate;
                        ok = !it->second.isPrivate || it->second.password == passwordHash(pass);
                        if (ok) {
                            joinedNow = !containsName(it->second.members, user);
                            addUnique(it->second.members, user);
                            addUnique(users[user].chats, chat);
                            if (joinedNow) {
                                joinMsg = StoredMessage{ nextMessageId++, chat, "", user + " joined chat", 0, "" };
                                it->second.messages.push_back(joinMsg);
                            }
                            saveStateLocked();
                        }
                    }
                }
                if (!ok) {
                    sendLine(s, "ERR|chat not found or password is wrong");
                    continue;
                }
                {
                    std::lock_guard<std::mutex> lock(clientsMtx);
                    addUnique(clients[s].chats, chat);
                }
                sendLine(s, "CHAT_JOINED|" + chat + "|0|" + (joinedPrivate ? "1" : "0"));
                sendHistory(s, chat);
                if (joinedNow) {
                    db.message(chat, "", joinMsg.body, 0, "");
                    broadcast(chat, packetFor(joinMsg), s);
                }
                log(user + " joined chat " + chat);
            } else if (parts[0] == "DIRECT" && parts.size() >= 2) {
                string peer = parts[1], user, chat;
                {
                    std::lock_guard<std::mutex> lock(clientsMtx);
                    user = clients[s].name;
                }
                if (user == "unknown") {
                    sendLine(s, "ERR|login first");
                    continue;
                }
                if (peer.empty() || peer == user) {
                    sendLine(s, "ERR|enter another user name");
                    continue;
                }
                {
                    std::lock_guard<std::mutex> lock(dataMtx);
                    if (!users.count(peer)) {
                        sendLine(s, "ERR|user not found");
                        continue;
                    }
                    chat = directChatName(user, peer);
                    if (containsName(users[user].chats, chat)) {
                        sendLine(s, "INFO|you already have this PM chat");
                        continue;
                    }
                    if (!chats.count(chat)) {
                        ChatRecord c;
                        c.name = chat;
                        c.isDirect = true;
                        c.owner = user;
                        c.members.push_back(user);
                        c.members.push_back(peer);
                        chats[chat] = c;
                    }
                    addUnique(chats[chat].members, user);
                    addUnique(chats[chat].members, peer);
                    addUnique(users[user].chats, chat);
                    addUnique(users[peer].chats, chat);
                    saveStateLocked();
                }
                {
                    std::lock_guard<std::mutex> lock(clientsMtx);
                    addUnique(clients[s].chats, chat);
                }
                addOnlineMemberChat(peer, chat);
                sendLine(s, "CHAT_JOINED|" + chat + "|0|0");
                sendToUser(peer, "CHAT_JOINED|" + chat + "|0|0");
                sendHistory(s, chat);
            } else if (parts[0] == "MSG" && parts.size() >= 4) {
                // Обычные сообщения сначала попадают в историю сервера, затем рассылаются онлайн-участникам.
                string chat = parts[1], body = parts[3], sender;
                int reply = std::atoi(parts[2].c_str());
                StoredMessage msg;
                {
                    std::lock_guard<std::mutex> lock(clientsMtx);
                    sender = clients[s].name;
                }
                {
                    std::lock_guard<std::mutex> lock(dataMtx);
                    if (!isMemberLocked(sender, chat)) {
                        sendLine(s, "ERR|you are not in this chat");
                        continue;
                    }
                    msg = StoredMessage{ nextMessageId++, chat, sender, body, reply, "" };
                    chats[chat].messages.push_back(msg);
                    saveStateLocked();
                }
                db.message(chat, sender, body, reply, "");
                broadcast(chat, packetFor(msg));
                log("message " + sender + " -> " + chat);
            } else if (parts[0] == "FWD" && parts.size() >= 4) {
                string chat = parts[1], forwardFrom = parts[2], body = parts[3], sender;
                StoredMessage msg;
                {
                    std::lock_guard<std::mutex> lock(clientsMtx);
                    sender = clients[s].name;
                }
                {
                    std::lock_guard<std::mutex> lock(dataMtx);
                    if (!isMemberLocked(sender, chat)) {
                        sendLine(s, "ERR|you are not in this chat");
                        continue;
                    }
                    msg = StoredMessage{ nextMessageId++, chat, sender, body, 0, forwardFrom };
                    chats[chat].messages.push_back(msg);
                    saveStateLocked();
                }
                db.message(chat, sender, body, 0, forwardFrom);
                broadcast(chat, packetFor(msg));
                log("forward " + sender + " -> " + chat);
            } else if (parts[0] == "RENAME" && parts.size() >= 3) {
                string oldName = parts[1], newName = parts[2], user;
                std::vector<string> members;
                {
                    std::lock_guard<std::mutex> lock(clientsMtx);
                    user = clients[s].name;
                }
                {
                    std::lock_guard<std::mutex> lock(dataMtx);
                    auto it = chats.find(oldName);
                    if (it == chats.end() || it->second.owner != user || it->second.isDirect || newName.empty() || chats.count(newName)) {
                        sendLine(s, "ERR|rename denied");
                        continue;
                    }
                    ChatRecord c = it->second;
                    chats.erase(it);
                    c.name = newName;
                    for (auto& m : c.messages) m.chat = newName;
                    chats[newName] = c;
                    members = c.members;
                    for (const auto& member : members) {
                        removeValue(users[member].chats, oldName);
                        addUnique(users[member].chats, newName);
                    }
                    saveStateLocked();
                }
                replaceOnlineChat(oldName, newName);
                for (const auto& member : members) sendToUser(member, "CHAT_RENAMED|" + oldName + "|" + newName);
            } else if (parts[0] == "SETPASS" && parts.size() >= 3) {
                string chat = parts[1], pass = parts[2], user;
                std::vector<string> kicked;
                {
                    std::lock_guard<std::mutex> lock(clientsMtx);
                    user = clients[s].name;
                }
                if (!pass.empty() && pass.size() < 5) {
                    sendLine(s, "ERR|password must be at least 5 chars");
                    continue;
                }
                {
                    std::lock_guard<std::mutex> lock(dataMtx);
                    auto it = chats.find(chat);
                    if (it == chats.end() || it->second.owner != user || it->second.isDirect) {
                        sendLine(s, "ERR|password change denied");
                        continue;
                    }
                    if (pass.empty() && it->second.isPrivate) {
                        sendLine(s, "ERR|private chat password cannot be empty");
                        continue;
                    }
                    if (!it->second.isPrivate) {
                        sendLine(s, "ERR|public chat has no password");
                        continue;
                    }
                    std::vector<string> oldMembers = it->second.members;
                    it->second.password = passwordHash(pass);
                    it->second.members.clear();
                    it->second.members.push_back(user);
                    for (const auto& member : oldMembers) {
                        if (member != user) {
                            removeValue(users[member].chats, chat);
                            kicked.push_back(member);
                        }
                    }
                    saveStateLocked();
                }
                removeOnlineChatExcept(chat, user);
                sendLine(s, "INFO|chat password updated");
                for (const auto& member : kicked) sendToUser(member, "CHAT_DELETED|" + chat);
            } else if (parts[0] == "DELETE" && parts.size() >= 2) {
                string chat = parts[1], user;
                std::vector<string> members;
                {
                    std::lock_guard<std::mutex> lock(clientsMtx);
                    user = clients[s].name;
                }
                {
                    std::lock_guard<std::mutex> lock(dataMtx);
                    auto it = chats.find(chat);
                    if (it == chats.end() || it->second.owner != user || it->second.isDirect) {
                        sendLine(s, "ERR|delete denied");
                        continue;
                    }
                    members = it->second.members;
                    chats.erase(it);
                    for (const auto& member : members) removeValue(users[member].chats, chat);
                    saveStateLocked();
                }
                removeOnlineChat(chat);
                for (const auto& member : members) sendToUser(member, "CHAT_DELETED|" + chat);
                log(user + " deleted chat " + chat);
            } else if (parts[0] == "LEAVE" && parts.size() >= 2) {
                string chat = parts[1], user;
                StoredMessage leaveMsg;
                bool direct = false;
                bool hasLeaveMsg = false;
                {
                    std::lock_guard<std::mutex> lock(clientsMtx);
                    user = clients[s].name;
                }
                {
                    std::lock_guard<std::mutex> lock(dataMtx);
                    auto it = chats.find(chat);
                    if (it == chats.end() || !containsName(it->second.members, user)) {
                        sendLine(s, "ERR|you are not in this chat");
                        continue;
                    }
                    direct = it->second.isDirect;
                    if (!direct && it->second.owner == user) {
                        sendLine(s, "ERR|admin cannot leave own chat, delete it instead");
                        continue;
                    }
                    removeValue(it->second.members, user);
                    removeValue(users[user].chats, chat);
                    if (!direct) {
                        leaveMsg = StoredMessage{ nextMessageId++, chat, "", user + " left chat", 0, "" };
                        it->second.messages.push_back(leaveMsg);
                        hasLeaveMsg = true;
                    }
                    saveStateLocked();
                }
                removeOnlineUserChat(user, chat);
                sendLine(s, "CHAT_DELETED|" + chat);
                if (hasLeaveMsg) {
                    db.message(chat, "", leaveMsg.body, 0, "");
                    broadcast(chat, packetFor(leaveMsg));
                }
                log(user + " left chat " + chat);
            }
        }
        {
            std::lock_guard<std::mutex> lock(clientsMtx);
            auto it = clients.find(s);
            if (it != clients.end()) log("client disconnected: " + it->second.name);
            clients.erase(s);
        }
        closesocket(s);
    }
};

void createServerApp() {
    (new ServerApp())->create();
}

