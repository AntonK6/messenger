#include "common.h"
#include "apps.h"

// Клиентское окно: вход, навигация по чатам, набор сообщений и состояние интерфейса.
class ClientApp {
    struct ChatMessage {
        int id{};
        string chat;
        string sender;
        string body;
        int replyTo{};
        string forwardFrom;
        string display;
    };

    struct ClientEvent {
        int kind{};
        ChatMessage msg;
        string text;
    };

    enum PendingKind { PendingNone, PendingReply, PendingForward };

    HWND wnd{}, hostEdit{}, portEdit{}, nameEdit{}, passEdit{}, pass2Edit{}, chatEdit{}, chatPassEdit{}, msgEdit{}, chatList{}, messageList{}, quoteText{};
    HWND hostLabel{}, portLabel{}, nameLabel{}, passLabel{}, pass2Label{}, chatLabel{}, chatPassLabel{}, chatsLabel{}, messagesLabel{};
    HWND authLoginRadio{}, authRegisterRadio{}, connectBtn{};
    HWND directModeRadio{}, groupModeRadio{}, createModeRadio{}, joinModeRadio{}, publicRadio{}, privateRadio{};
    HWND createBtn{}, joinBtn{}, directBtn{}, editBtn{}, renameBtn{}, passBtn{}, deleteBtn{}, leaveBtn{}, sendBtn{};
    SOCKET sock = INVALID_SOCKET;
    std::atomic<bool> connected{ false };
    std::thread recvThread;
    SqliteLog db;
    std::vector<string> chats;
    std::set<string> adminChats;
    std::set<string> privateChats;
    std::map<string, std::vector<ChatMessage>> messages;
    std::map<int, ChatMessage> byId;
    string currentChat;
    PendingKind pendingKind = PendingNone;
    ChatMessage pendingMessage;
    bool authenticated = false;
    bool adminEditOpen = false;
    bool msgPlaceholder = false;
    WNDPROC oldMsgEditProc{};
    HFONT uiFont{}, titleFont{};
    HBRUSH bgBrush{}, inputBrush{};
    COLORREF bgColor = RGB(241, 245, 249);
    COLORREF textColor = RGB(30, 41, 59);
    COLORREF mutedTextColor = RGB(71, 85, 105);
    COLORREF placeholderColor = RGB(148, 163, 184);

public:
    void create() {
        WNDCLASSW wc{};
        wc.lpfnWndProc = proc;
        wc.hInstance = gInst;
        wc.lpszClassName = L"MessengerClientWindow";
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
        RegisterClassW(&wc);
        wnd = CreateWindowW(wc.lpszClassName, L"Messenger Client", WS_OVERLAPPEDWINDOW,
            CW_USEDEFAULT, CW_USEDEFAULT, 980, 680, nullptr, nullptr, gInst, this);
        ShowWindow(wnd, SW_SHOW);
        updateVisibleControls(true);
        db.open("client_messages.db", "client.log");
    }

    static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
        ClientApp* self = reinterpret_cast<ClientApp*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (m == WM_NCCREATE) {
            self = reinterpret_cast<ClientApp*>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams);
            SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            self->wnd = h;
        }
        if (!self) return DefWindowProcW(h, m, w, l);
        return self->handle(m, w, l);
    }

    LRESULT handle(UINT m, WPARAM w, LPARAM l) {
        switch (m) {
        case WM_ERASEBKGND: {
            RECT rc{};
            GetClientRect(wnd, &rc);
            FillRect(reinterpret_cast<HDC>(w), &rc, bgBrush ? bgBrush : reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1));
            return 1;
        }
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLORBTN: {
            HDC dc = reinterpret_cast<HDC>(w);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, mutedTextColor);
            return reinterpret_cast<LRESULT>(bgBrush ? bgBrush : GetStockObject(WHITE_BRUSH));
        }
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORLISTBOX: {
            HDC dc = reinterpret_cast<HDC>(w);
            SetTextColor(dc, reinterpret_cast<HWND>(l) == msgEdit && msgPlaceholder ? placeholderColor : textColor);
            SetBkColor(dc, RGB(255, 255, 255));
            return reinterpret_cast<LRESULT>(inputBrush ? inputBrush : GetStockObject(WHITE_BRUSH));
        }
        case WM_CREATE:
            initUiResources();
            authLoginRadio = CreateWindowW(L"BUTTON", L"Login", WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON | WS_GROUP, 18, 16, 70, 24, wnd, (HMENU)12, gInst, nullptr);
            authRegisterRadio = CreateWindowW(L"BUTTON", L"Register", WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON, 92, 16, 96, 24, wnd, (HMENU)13, gInst, nullptr);
            SendMessageW(authLoginRadio, BM_SETCHECK, BST_CHECKED, 0);

            hostLabel = CreateWindowW(L"STATIC", L"Host", WS_CHILD | WS_VISIBLE, 212, 20, 38, 22, wnd, nullptr, gInst, nullptr);
            hostEdit = CreateWindowW(L"EDIT", L"127.0.0.1", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL, 252, 16, 128, 28, wnd, nullptr, gInst, nullptr);
            portLabel = CreateWindowW(L"STATIC", L"Port", WS_CHILD | WS_VISIBLE, 394, 20, 36, 22, wnd, nullptr, gInst, nullptr);
            portEdit = CreateWindowW(L"EDIT", L"5555", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL, 432, 16, 64, 28, wnd, nullptr, gInst, nullptr);
            nameLabel = CreateWindowW(L"STATIC", L"Name", WS_CHILD | WS_VISIBLE, 512, 20, 44, 22, wnd, nullptr, gInst, nullptr);
            nameEdit = CreateWindowW(L"EDIT", L"user", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL, 558, 16, 116, 28, wnd, nullptr, gInst, nullptr);
            passLabel = CreateWindowW(L"STATIC", L"Pass", WS_CHILD | WS_VISIBLE, 688, 20, 40, 22, wnd, nullptr, gInst, nullptr);
            passEdit = CreateWindowW(L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_PASSWORD | ES_AUTOHSCROLL, 730, 16, 96, 28, wnd, nullptr, gInst, nullptr);
            pass2Label = CreateWindowW(L"STATIC", L"Again", WS_CHILD | WS_VISIBLE, 688, 52, 46, 22, wnd, nullptr, gInst, nullptr);
            pass2Edit = CreateWindowW(L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_PASSWORD | ES_AUTOHSCROLL, 730, 48, 96, 28, wnd, nullptr, gInst, nullptr);
            connectBtn = CreateWindowW(L"BUTTON", L"Login", WS_CHILD | WS_VISIBLE, 846, 15, 96, 30, wnd, (HMENU)1, gInst, nullptr);

            directModeRadio = CreateWindowW(L"BUTTON", L"User", WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON | WS_GROUP, 18, 62, 72, 24, wnd, (HMENU)14, gInst, nullptr);
            groupModeRadio = CreateWindowW(L"BUTTON", L"Group", WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON, 92, 62, 82, 24, wnd, (HMENU)15, gInst, nullptr);
            SendMessageW(directModeRadio, BM_SETCHECK, BST_CHECKED, 0);
            createModeRadio = CreateWindowW(L"BUTTON", L"Create", WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON | WS_GROUP, 190, 62, 82, 24, wnd, (HMENU)16, gInst, nullptr);
            joinModeRadio = CreateWindowW(L"BUTTON", L"Join", WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON, 278, 62, 68, 24, wnd, (HMENU)17, gInst, nullptr);
            publicRadio = CreateWindowW(L"BUTTON", L"Public", WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON | WS_GROUP, 360, 62, 78, 24, wnd, (HMENU)18, gInst, nullptr);
            privateRadio = CreateWindowW(L"BUTTON", L"Private", WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON, 444, 62, 82, 24, wnd, (HMENU)19, gInst, nullptr);
            SendMessageW(createModeRadio, BM_SETCHECK, BST_CHECKED, 0);
            SendMessageW(publicRadio, BM_SETCHECK, BST_CHECKED, 0);

            chatLabel = CreateWindowW(L"STATIC", L"User", WS_CHILD | WS_VISIBLE, 18, 104, 80, 22, wnd, nullptr, gInst, nullptr);
            chatEdit = CreateWindowW(L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL, 82, 100, 190, 30, wnd, nullptr, gInst, nullptr);
            chatPassLabel = CreateWindowW(L"STATIC", L"Password", WS_CHILD | WS_VISIBLE, 288, 104, 74, 22, wnd, nullptr, gInst, nullptr);
            chatPassEdit = CreateWindowW(L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_PASSWORD | ES_AUTOHSCROLL, 364, 100, 146, 30, wnd, nullptr, gInst, nullptr);
            directBtn = CreateWindowW(L"BUTTON", L"Open", WS_CHILD | WS_VISIBLE, 528, 99, 86, 32, wnd, (HMENU)6, gInst, nullptr);
            createBtn = CreateWindowW(L"BUTTON", L"Create", WS_CHILD | WS_VISIBLE, 528, 99, 86, 32, wnd, (HMENU)2, gInst, nullptr);
            joinBtn = CreateWindowW(L"BUTTON", L"Join", WS_CHILD | WS_VISIBLE, 528, 99, 86, 32, wnd, (HMENU)5, gInst, nullptr);

            editBtn = CreateWindowW(L"BUTTON", L"Edit", WS_CHILD | WS_VISIBLE, 634, 99, 78, 32, wnd, (HMENU)20, gInst, nullptr);
            renameBtn = CreateWindowW(L"BUTTON", L"Rename", WS_CHILD | WS_VISIBLE, 718, 99, 86, 32, wnd, (HMENU)7, gInst, nullptr);
            passBtn = CreateWindowW(L"BUTTON", L"Set pass", WS_CHILD | WS_VISIBLE, 812, 99, 92, 32, wnd, (HMENU)8, gInst, nullptr);
            deleteBtn = CreateWindowW(L"BUTTON", L"Delete", WS_CHILD | WS_VISIBLE, 718, 136, 86, 28, wnd, (HMENU)9, gInst, nullptr);
            leaveBtn = CreateWindowW(L"BUTTON", L"Leave", WS_CHILD | WS_VISIBLE, 812, 136, 92, 28, wnd, (HMENU)21, gInst, nullptr);

            chatsLabel = CreateWindowW(L"STATIC", L"Chats", WS_CHILD | WS_VISIBLE, 18, 150, 220, 26, wnd, nullptr, gInst, nullptr);
            chatList = CreateWindowW(L"LISTBOX", L"", WS_CHILD | WS_VISIBLE | WS_BORDER | WS_VSCROLL | LBS_NOTIFY,
                18, 180, 250, 380, wnd, (HMENU)10, gInst, nullptr);
            messagesLabel = CreateWindowW(L"STATIC", L"Messages", WS_CHILD | WS_VISIBLE, 288, 150, 220, 26, wnd, nullptr, gInst, nullptr);
            messageList = CreateWindowW(L"LISTBOX", L"", WS_CHILD | WS_VISIBLE | WS_BORDER | WS_VSCROLL | LBS_NOTIFY,
                288, 180, 654, 380, wnd, (HMENU)11, gInst, nullptr);
            quoteText = CreateWindowW(L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFTNOWORDWRAP,
                18, 570, 924, 22, wnd, nullptr, gInst, nullptr);
            msgEdit = CreateWindowW(L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL,
                18, 604, 806, 32, wnd, nullptr, gInst, nullptr);
            SetWindowLongPtrW(msgEdit, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
            oldMsgEditProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(msgEdit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(msgEditProc)));
            sendBtn = CreateWindowW(L"BUTTON", L"Send", WS_CHILD | WS_VISIBLE, 842, 603, 100, 34, wnd, (HMENU)3, gInst, nullptr);
            applyFonts();
            showMessagePlaceholder();
            SendMessageW(chatList, LB_SETITEMHEIGHT, 0, 28);
            SendMessageW(messageList, LB_SETITEMHEIGHT, 0, 24);
            loadChats();
            refreshChats();
            refreshMessages();
            updateVisibleControls();
            break;
        case WM_COMMAND:
            if (LOWORD(w) == 1) connectServer();
            if (LOWORD(w) == 2) createChat();
            if (LOWORD(w) == 3) sendMessage();
            if (LOWORD(w) == 5) joinChat();
            if (LOWORD(w) == 6) startDirectChat();
            if (LOWORD(w) == 7) renameChat();
            if (LOWORD(w) == 8) setChatPassword();
            if (LOWORD(w) == 9) deleteChat();
            if (LOWORD(w) == 21) leaveChat();
            if (LOWORD(w) == 10 && HIWORD(w) == LBN_SELCHANGE) selectChatFromList();
            if (LOWORD(w) == 11 && HIWORD(w) == LBN_DBLCLK) showMessageMenu();
            if (LOWORD(w) == 12) setAuthMode(false);
            if (LOWORD(w) == 13) setAuthMode(true);
            if (LOWORD(w) == 14) setChatMode(true);
            if (LOWORD(w) == 15) setChatMode(false);
            if (LOWORD(w) == 16) setGroupMode(true);
            if (LOWORD(w) == 17) setGroupMode(false);
            if (LOWORD(w) == 18 || LOWORD(w) == 19) updateVisibleControls();
            if (LOWORD(w) == 20) toggleAdminEdit();
            break;
        case WM_SEND_NOW:
            sendMessage();
            break;
        case WM_CONTEXTMENU:
            if ((HWND)w == messageList) showMessageMenu();
            break;
        case WM_NETMSG:
            handleClientEvent(reinterpret_cast<ClientEvent*>(l));
            break;
        case WM_DESTROY:
            disconnect();
            saveChats();
            cleanupUiResources();
            PostQuitMessage(0);
            break;
        }
        return DefWindowProcW(wnd, m, w, l);
    }

    static LRESULT CALLBACK msgEditProc(HWND h, UINT m, WPARAM w, LPARAM l) {
        auto* self = reinterpret_cast<ClientApp*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (m == WM_KEYDOWN && w == VK_RETURN && self) {
            PostMessageW(self->wnd, WM_SEND_NOW, 0, 0);
            return 0;
        }
        if (self && self->msgPlaceholder) {
            if (m == WM_CHAR && w >= 32) self->clearMessagePlaceholder();
            if (m == WM_KEYDOWN && (w == VK_BACK || w == VK_DELETE)) self->clearMessagePlaceholder();
            if (m == WM_PASTE || m == WM_CUT || m == WM_CLEAR) self->clearMessagePlaceholder();
        }
        return self && self->oldMsgEditProc ? CallWindowProcW(self->oldMsgEditProc, h, m, w, l) : DefWindowProcW(h, m, w, l);
    }

    bool checked(HWND h) {
        return SendMessageW(h, BM_GETCHECK, 0, 0) == BST_CHECKED;
    }

    void initUiResources() {
        if (!uiFont) {
            uiFont = CreateFontW(-16, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        }
        if (!titleFont) {
            titleFont = CreateFontW(-19, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        }
        if (!bgBrush) bgBrush = CreateSolidBrush(bgColor);
        if (!inputBrush) inputBrush = CreateSolidBrush(RGB(255, 255, 255));
    }

    void setFont(HWND h, HFONT font) {
        if (h && font) SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    }

    void applyFonts() {
        HWND controls[] = {
            hostEdit, portEdit, nameEdit, passEdit, pass2Edit, chatEdit, chatPassEdit, msgEdit,
            authLoginRadio, authRegisterRadio, connectBtn, directModeRadio, groupModeRadio,
            createModeRadio, joinModeRadio, publicRadio, privateRadio, createBtn, joinBtn,
            directBtn, editBtn, renameBtn, passBtn, deleteBtn, leaveBtn, sendBtn,
            hostLabel, portLabel, nameLabel, passLabel, pass2Label, chatLabel, chatPassLabel,
            quoteText, chatList, messageList
        };
        for (HWND h : controls) setFont(h, uiFont);
        setFont(chatsLabel, titleFont);
        setFont(messagesLabel, titleFont);
    }

    void cleanupUiResources() {
        if (uiFont) {
            DeleteObject(uiFont);
            uiFont = nullptr;
        }
        if (titleFont) {
            DeleteObject(titleFont);
            titleFont = nullptr;
        }
        if (bgBrush) {
            DeleteObject(bgBrush);
            bgBrush = nullptr;
        }
        if (inputBrush) {
            DeleteObject(inputBrush);
            inputBrush = nullptr;
        }
    }

    void show(HWND h, bool visible) {
        if (!h) return;
        bool currentlyVisible = IsWindowVisible(h) != FALSE;
        if (currentlyVisible == visible) return;
        ShowWindow(h, visible ? SW_SHOW : SW_HIDE);
    }

    void focusMessageInput() {
        if (authenticated && !currentChat.empty() && msgEdit && IsWindowVisible(msgEdit)) {
            SetFocus(msgEdit);
        }
    }

    string messagePlaceholderText() {
        return "\xD0\xA1\xD0\xBE\xD0\xBE\xD0\xB1\xD1\x89\xD0\xB5\xD0\xBD\xD0\xB8\xD0\xB5...";
    }

    void showMessagePlaceholder() {
        if (!msgEdit || !getText(msgEdit).empty()) return;
        msgPlaceholder = true;
        setText(msgEdit, messagePlaceholderText());
        SendMessageW(msgEdit, EM_SETSEL, 0, 0);
        InvalidateRect(msgEdit, nullptr, TRUE);
    }

    void clearMessagePlaceholder() {
        if (!msgPlaceholder) return;
        msgPlaceholder = false;
        setText(msgEdit, "");
        InvalidateRect(msgEdit, nullptr, TRUE);
    }

    string messageInputText() {
        return msgPlaceholder ? "" : cleanWireText(getText(msgEdit));
    }

    void setAuthMode(bool registerMode) {
        SendMessageW(authLoginRadio, BM_SETCHECK, registerMode ? BST_UNCHECKED : BST_CHECKED, 0);
        SendMessageW(authRegisterRadio, BM_SETCHECK, registerMode ? BST_CHECKED : BST_UNCHECKED, 0);
        if (!registerMode) setText(pass2Edit, "");
        updateVisibleControls(true);
    }

    void setChatMode(bool directMode) {
        SendMessageW(directModeRadio, BM_SETCHECK, directMode ? BST_CHECKED : BST_UNCHECKED, 0);
        SendMessageW(groupModeRadio, BM_SETCHECK, directMode ? BST_UNCHECKED : BST_CHECKED, 0);
        updateVisibleControls(true);
    }

    void setGroupMode(bool createMode) {
        SendMessageW(createModeRadio, BM_SETCHECK, createMode ? BST_CHECKED : BST_UNCHECKED, 0);
        SendMessageW(joinModeRadio, BM_SETCHECK, createMode ? BST_UNCHECKED : BST_CHECKED, 0);
        updateVisibleControls();
    }

    void updateVisibleControls(bool fullRedraw = false) {
        // Все правила видимости контролов находятся здесь, а обработчики кнопок только меняют состояние.
        bool reg = checked(authRegisterRadio);
        SetWindowTextW(connectBtn, reg ? L"Register" : L"Login");
        show(pass2Label, false);
        show(pass2Edit, false);
        if (reg) {
            show(pass2Label, true);
            show(pass2Edit, true);
        } else {
            setText(pass2Edit, "");
        }

        show(directModeRadio, false);
        show(groupModeRadio, false);
        show(chatsLabel, false);
        show(chatList, false);
        show(messagesLabel, false);
        show(messageList, false);
        show(quoteText, false);
        show(msgEdit, false);
        show(sendBtn, false);
        show(createModeRadio, false);
        show(joinModeRadio, false);
        show(publicRadio, false);
        show(privateRadio, false);
        show(chatLabel, false);
        show(chatEdit, false);
        show(chatPassLabel, false);
        show(chatPassEdit, false);
        show(directBtn, false);
        show(createBtn, false);
        show(joinBtn, false);
        show(editBtn, false);
        show(renameBtn, false);
        show(passBtn, false);
        show(deleteBtn, false);
        show(leaveBtn, false);

        if (!authenticated) return;

        show(directModeRadio, true);
        show(groupModeRadio, true);
        show(chatsLabel, true);
        show(chatList, true);
        show(messagesLabel, true);
        show(messageList, true);
        show(quoteText, true);
        show(msgEdit, true);
        show(sendBtn, true);

        bool direct = checked(directModeRadio);
        bool group = checked(groupModeRadio);
        bool create = checked(createModeRadio);
        bool priv = checked(privateRadio);

        SetWindowTextW(chatLabel, direct ? L"User:" : L"Chat:");
        show(chatLabel, true);
        show(chatEdit, true);

        if (direct) {
            show(directBtn, true);
        } else if (group) {
            show(createModeRadio, true);
            show(joinModeRadio, true);
            if (create) {
                show(publicRadio, true);
                show(privateRadio, true);
                show(createBtn, true);
                if (priv) {
                    show(chatPassLabel, true);
                    show(chatPassEdit, true);
                } else {
                    setText(chatPassEdit, "");
                }
            } else {
                show(joinBtn, true);
                show(chatPassLabel, true);
                show(chatPassEdit, true);
            }
        }

        bool admin = !currentChat.empty() && adminChats.count(currentChat) != 0;
        bool privateAdmin = admin && privateChats.count(currentChat) != 0;
        bool directChat = isDirectChat(currentChat);
        if (!currentChat.empty() && (!admin || directChat)) show(leaveBtn, true);
        if (adminEditOpen && !privateAdmin) {
            show(chatPassLabel, false);
            show(chatPassEdit, false);
            setText(chatPassEdit, "");
        }
        if (admin) {
            SetWindowTextW(editBtn, adminEditOpen ? L"Back" : L"Edit");
            show(editBtn, true);
        }
        if (admin && adminEditOpen) {
            show(renameBtn, true);
            show(deleteBtn, true);
            if (privateAdmin) {
                show(passBtn, true);
                show(chatPassLabel, true);
                show(chatPassEdit, true);
            }
        }
        if (fullRedraw) RedrawWindow(wnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
        focusMessageInput();
    }

    void toggleAdminEdit() {
        adminEditOpen = !adminEditOpen;
        updateVisibleControls(true);
    }

    void showNotice(const string& text) {
        MessageBoxW(wnd, widen(text).c_str(), L"Messenger", MB_OK);
    }

    string cleanWireText(string s) {
        for (char& c : s) {
            if (c == '|') c = '/';
            if (c == '\r' || c == '\n') c = ' ';
        }
        return s;
    }

    void postLog(const string& s) {
        db.event("client", s);
        auto* e = new ClientEvent();
        e->kind = 0;
        e->text = nowText() + " " + s;
        PostMessageW(wnd, WM_NETMSG, 0, reinterpret_cast<LPARAM>(e));
    }

    void loadChats() {
        chats.clear();
    }

    void saveChats() {
    }

    void addChatLocal(const string& chat) {
        if (chat.empty()) return;
        if (std::find(chats.begin(), chats.end(), chat) == chats.end()) {
            chats.push_back(chat);
            refreshChats();
        }
        if (currentChat.empty()) selectChat(chat);
    }

    void markAdmin(const string& chat, bool isAdmin) {
        if (isAdmin) adminChats.insert(chat);
        else adminChats.erase(chat);
        refreshChats();
        updateVisibleControls();
    }

    void markPrivate(const string& chat, bool isPrivate) {
        if (isPrivate) privateChats.insert(chat);
        else privateChats.erase(chat);
        updateVisibleControls();
    }

    void removeChatLocal(const string& chat) {
        removeValue(chats, chat);
        adminChats.erase(chat);
        privateChats.erase(chat);
        messages.erase(chat);
        if (currentChat == chat) {
            currentChat = chats.empty() ? "" : chats.front();
            setText(chatEdit, currentChat.empty() ? "" : (isDirectChat(currentChat) ? directPeerName(currentChat) : currentChat));
            clearPending();
        }
        refreshChats();
        refreshMessages();
        updateVisibleControls();
    }

    void renameChatLocal(const string& oldName, const string& newName) {
        for (auto& chat : chats) if (chat == oldName) chat = newName;
        if (adminChats.erase(oldName)) adminChats.insert(newName);
        if (privateChats.erase(oldName)) privateChats.insert(newName);
        auto it = messages.find(oldName);
        if (it != messages.end()) {
            messages[newName] = it->second;
            for (auto& msg : messages[newName]) msg.chat = newName;
            messages.erase(it);
        }
        if (currentChat == oldName) currentChat = newName;
        refreshChats();
        refreshMessages();
    }

    bool isDirectChat(const string& chat) {
        return chat.rfind("@dm:", 0) == 0;
    }

    string directPeerName(const string& chat) {
        if (!isDirectChat(chat)) return "";
        string pair = chat.substr(4);
        auto names = split(pair, '~');
        string me = cleanWireText(getText(nameEdit));
        if (names.size() >= 2) return names[0] == me ? names[1] : names[0];
        return pair;
    }

    string chatDisplayName(const string& chat) {
        return isDirectChat(chat) ? "PM " + directPeerName(chat) : chat;
    }

    void refreshChats() {
        // Перерисовываем левый список, сохраняя текущую позицию прокрутки.
        int topIndex = (int)SendMessageW(chatList, LB_GETTOPINDEX, 0, 0);
        SendMessageW(chatList, LB_RESETCONTENT, 0, 0);
        for (const auto& chat : chats) {
            string label = chatDisplayName(chat) + (adminChats.count(chat) ? " (adm)" : "");
            SendMessageW(chatList, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(widen(label).c_str()));
        }
        if (topIndex > 0) SendMessageW(chatList, LB_SETTOPINDEX, (WPARAM)topIndex, 0);
        auto it = std::find(chats.begin(), chats.end(), currentChat);
        if (it != chats.end()) SendMessageW(chatList, LB_SETCURSEL, (WPARAM)(it - chats.begin()), 0);
    }

    string makeDisplay(const ChatMessage& msg) {
        if (msg.sender.empty()) return msg.body;
        if (!msg.forwardFrom.empty()) {
            return msg.sender + " (forvard from " + msg.forwardFrom + ": " + msg.body + ")";
        }
        string text = msg.sender + ": " + msg.body;
        if (msg.replyTo != 0) {
            auto it = byId.find(msg.replyTo);
            if (it != byId.end()) text += " (reply to " + it->second.sender + ": " + it->second.body + ")";
            else text += " (reply to message)";
        }
        return text;
    }

    void refreshMessages() {
        // Список сообщений всегда прокручивается вниз, чтобы пользователь видел последние сообщения.
        SendMessageW(messageList, LB_RESETCONTENT, 0, 0);
        for (auto& msg : messages[currentChat]) {
            msg.display = makeDisplay(msg);
            SendMessageW(messageList, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(widen(msg.display).c_str()));
        }
        scrollMessagesToBottom();
    }

    void scrollMessagesToBottom() {
        int count = (int)SendMessageW(messageList, LB_GETCOUNT, 0, 0);
        if (count <= 0) return;
        RECT rc{};
        GetClientRect(messageList, &rc);
        int itemHeight = (int)SendMessageW(messageList, LB_GETITEMHEIGHT, 0, 0);
        int visibleRows = itemHeight > 0 ? (rc.bottom - rc.top) / itemHeight : 1;
        if (visibleRows < 1) visibleRows = 1;
        int topIndex = count - visibleRows;
        if (topIndex < 0) topIndex = 0;
        SendMessageW(messageList, LB_SETTOPINDEX, (WPARAM)topIndex, 0);
    }

    void selectChat(const string& chat) {
        currentChat = chat;
        setText(chatEdit, isDirectChat(chat) ? directPeerName(chat) : chat);
        clearPending();
        adminEditOpen = false;
        refreshChats();
        refreshMessages();
        updateVisibleControls();
    }

    void selectChatFromList() {
        int idx = (int)SendMessageW(chatList, LB_GETCURSEL, 0, 0);
        if (idx >= 0 && idx < (int)chats.size()) selectChat(chats[idx]);
    }

    ChatMessage* selectedMessage() {
        int idx = (int)SendMessageW(messageList, LB_GETCURSEL, 0, 0);
        auto& list = messages[currentChat];
        if (idx < 0 || idx >= (int)list.size()) return nullptr;
        return &list[idx];
    }

    void setPending(PendingKind kind, const ChatMessage& msg) {
        pendingKind = kind;
        pendingMessage = msg;
        string label = (kind == PendingReply ? "Reply to " : "Forward ");
        label += msg.sender + ": " + msg.body;
        setText(quoteText, label);
        if (kind == PendingForward) setText(msgEdit, "");
        SetFocus(msgEdit);
    }

    void clearPending() {
        pendingKind = PendingNone;
        pendingMessage = ChatMessage{};
        setText(quoteText, "");
    }

    void showMessageMenu() {
        POINT p{};
        GetCursorPos(&p);
        POINT local = p;
        ScreenToClient(messageList, &local);
        DWORD hit = (DWORD)SendMessageW(messageList, LB_ITEMFROMPOINT, 0, MAKELPARAM(local.x, local.y));
        int hitIndex = LOWORD(hit);
        if (HIWORD(hit) == 0 && hitIndex >= 0) SendMessageW(messageList, LB_SETCURSEL, hitIndex, 0);
        ChatMessage* msg = selectedMessage();
        if (!msg) return;
        HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_STRING, 101, L"Reply");
        AppendMenuW(menu, MF_STRING, 102, L"Forward");
        int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, p.x, p.y, 0, wnd, nullptr);
        DestroyMenu(menu);
        if (cmd == 101) setPending(PendingReply, *msg);
        if (cmd == 102) chooseForwardChat(*msg);
        focusMessageInput();
    }

    void chooseForwardChat(const ChatMessage& msg) {
        string target = showChatChooser();
        if (target.empty()) return;
        selectChat(target);
        setPending(PendingForward, msg);
    }

    string showChatChooser() {
        if (chats.empty()) return "";
        HMENU menu = CreatePopupMenu();
        for (size_t i = 0; i < chats.size(); ++i) {
            AppendMenuW(menu, MF_STRING, 200 + (UINT)i, widen(chatDisplayName(chats[i])).c_str());
        }
        POINT p{};
        GetCursorPos(&p);
        SetForegroundWindow(wnd);
        int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, p.x, p.y, 0, wnd, nullptr);
        DestroyMenu(menu);
        if (cmd >= 200 && cmd < 200 + (int)chats.size()) return chats[cmd - 200];
        return "";
    }

    void handleClientEvent(ClientEvent* e) {
        if (!e) return;
        // Сетевые события сначала переносятся в UI-поток, и только потом меняют Win32-контролы.
        if (e->kind == 0) {
            showNotice(e->text);
        } else if (e->kind == 2) {
            auto p = split(e->text, '|');
            if (!p.empty()) {
                addChatLocal(p[0]);
                markAdmin(p[0], p.size() >= 2 && p[1] == "1");
                markPrivate(p[0], p.size() >= 3 && p[2] == "1");
            }
        } else if (e->kind == 3) {
            removeChatLocal(e->text);
            showNotice("chat removed from your list");
        } else if (e->kind == 4) {
            auto p = split(e->text, '|');
            if (p.size() >= 2) {
                renameChatLocal(p[0], p[1]);
                showNotice("chat renamed");
            }
        } else if (e->kind == 5) {
            authenticated = true;
            updateVisibleControls();
            showNotice(e->text);
        } else {
            addChatLocal(e->msg.chat);
            byId[e->msg.id] = e->msg;
            e->msg.display = makeDisplay(e->msg);
            messages[e->msg.chat].push_back(e->msg);
            db.message(e->msg.chat, e->msg.sender, e->msg.body, e->msg.replyTo, e->msg.forwardFrom);
        }
        refreshMessages();
        updateVisibleControls();
        delete e;
    }

    void connectServer() {
        // Подключаемся лениво: создаём сокет только при первом Login/Register, затем отправляем команду.
        bool reg = checked(authRegisterRadio);
        string pass = cleanWireText(getText(passEdit));
        if (reg && pass != cleanWireText(getText(pass2Edit))) {
            showNotice("passwords do not match");
            return;
        }
        if (connected) {
            sendLine(sock, string(reg ? "REGISTER|" : "LOGIN|") + cleanWireText(getText(nameEdit)) + "|" + pass);
            return;
        }
        string host = getText(hostEdit);
        string port = getText(portEdit);
        addrinfo hints{}, *res = nullptr;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0) {
            showNotice("address lookup failed");
            return;
        }
        sock = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
        if (::connect(sock, res->ai_addr, (int)res->ai_addrlen) == SOCKET_ERROR) {
            freeaddrinfo(res);
            closesocket(sock);
            sock = INVALID_SOCKET;
            showNotice("connect failed");
            return;
        }
        freeaddrinfo(res);
        connected = true;
        authenticated = false;
        chats.clear();
        adminChats.clear();
        messages.clear();
        byId.clear();
        currentChat.clear();
        refreshChats();
        refreshMessages();
        sendLine(sock, string(reg ? "REGISTER|" : "LOGIN|") + cleanWireText(getText(nameEdit)) + "|" + pass);
        recvThread = std::thread([this] { recvLoop(); });
    }

    bool ensureConnected() {
        if (connected) return true;
        showNotice("connect first");
        return false;
    }

    void registerUser() {
        if (!connected) {
            string host = getText(hostEdit);
            string port = getText(portEdit);
            addrinfo hints{}, *res = nullptr;
            hints.ai_family = AF_INET;
            hints.ai_socktype = SOCK_STREAM;
            if (getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0) {
                postLog("address lookup failed");
                return;
            }
            sock = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
            if (::connect(sock, res->ai_addr, (int)res->ai_addrlen) == SOCKET_ERROR) {
                freeaddrinfo(res);
                closesocket(sock);
                sock = INVALID_SOCKET;
                postLog("connect failed");
                return;
            }
            freeaddrinfo(res);
            connected = true;
            recvThread = std::thread([this] { recvLoop(); });
        }
        sendLine(sock, "REGISTER|" + cleanWireText(getText(nameEdit)) + "|" + cleanWireText(getText(passEdit)));
    }

    void disconnect() {
        connected = false;
        authenticated = false;
        if (sock != INVALID_SOCKET) {
            shutdown(sock, SD_BOTH);
            closesocket(sock);
            sock = INVALID_SOCKET;
        }
        if (recvThread.joinable()) recvThread.join();
    }

    void joinChat() {
        if (!ensureConnected()) return;
        string chat = cleanWireText(getText(chatEdit));
        string pass = cleanWireText(getText(chatPassEdit));
        if (chat.empty()) return;
        sendLine(sock, "JOIN|" + chat + "|" + pass);
    }

    void createChat() {
        if (!ensureConnected()) return;
        string chat = cleanWireText(getText(chatEdit));
        string pass = cleanWireText(getText(chatPassEdit));
        bool priv = checked(privateRadio);
        if (chat.empty()) return;
        if (priv && pass.size() < 5) {
            showNotice("private chat password must be at least 5 chars");
            return;
        }
        sendLine(sock, "CREATE|" + chat + "|" + (priv ? "1" : "0") + "|" + pass);
    }

    void startDirectChat() {
        if (!ensureConnected()) return;
        string user = cleanWireText(getText(chatEdit));
        if (user.empty()) return;
        string me = cleanWireText(getText(nameEdit));
        string chat = directChatName(me, user);
        if (std::find(chats.begin(), chats.end(), chat) != chats.end()) {
            showNotice("you already have this PM chat");
            focusMessageInput();
            return;
        }
        sendLine(sock, "DIRECT|" + user);
    }

    void renameChat() {
        if (!ensureConnected() || currentChat.empty()) return;
        string newName = cleanWireText(getText(chatEdit));
        if (newName.empty()) return;
        sendLine(sock, "RENAME|" + currentChat + "|" + newName);
    }

    void setChatPassword() {
        if (!ensureConnected() || currentChat.empty()) return;
        string pass = cleanWireText(getText(chatPassEdit));
        if (!pass.empty() && pass.size() < 5) {
            showNotice("password must be at least 5 chars");
            return;
        }
        sendLine(sock, "SETPASS|" + currentChat + "|" + pass);
    }

    void deleteChat() {
        if (!ensureConnected() || currentChat.empty()) return;
        sendLine(sock, "DELETE|" + currentChat);
    }

    void leaveChat() {
        if (!ensureConnected() || currentChat.empty()) return;
        sendLine(sock, "LEAVE|" + currentChat);
    }

    void sendMessage() {
        if (!connected || currentChat.empty()) return;
        string body = pendingKind == PendingForward ? pendingMessage.body : messageInputText();
        if (body.empty()) return;
        int replyId = pendingKind == PendingReply ? pendingMessage.id : 0;
        if (pendingKind == PendingForward) {
            sendLine(sock, "FWD|" + currentChat + "|" + pendingMessage.sender + "|" + body);
            db.message(currentChat, getText(nameEdit), body, 0, pendingMessage.sender);
        } else {
            sendLine(sock, "MSG|" + currentChat + "|" + std::to_string(replyId) + "|" + body);
            db.message(currentChat, getText(nameEdit), body, replyId, "");
        }
        msgPlaceholder = false;
        setText(msgEdit, "");
        clearPending();
        showMessagePlaceholder();
        focusMessageInput();
    }

    void recvLoop() {
        string line;
        while (connected && recvLine(sock, line)) {
            auto p = split(line, '|');
            // Поток приёма парсит пакеты протокола и отправляет короткие события в UI-поток.
            if (p.size() >= 6 && p[0] == "MSG") {
                auto* e = new ClientEvent();
                e->kind = 1;
                e->msg.id = std::atoi(p[3].c_str());
                e->msg.chat = p[1];
                e->msg.sender = p[2];
                e->msg.replyTo = std::atoi(p[4].c_str());
                e->msg.body = p[5];
                if (p.size() >= 7) e->msg.forwardFrom = p[6];
                PostMessageW(wnd, WM_NETMSG, 0, reinterpret_cast<LPARAM>(e));
            } else if (p.size() >= 2 && (p[0] == "INFO" || p[0] == "ERR" || p[0] == "AUTHOK")) {
                auto* e = new ClientEvent();
                e->kind = p[0] == "AUTHOK" ? 5 : 0;
                if (p[0] == "AUTHOK") e->text = p[1] == "registered" ? "you are registered" : "you are logged in";
                else if (p[0] == "ERR") e->text = string("error: ") + p[1];
                else e->text = p[1];
                PostMessageW(wnd, WM_NETMSG, 0, reinterpret_cast<LPARAM>(e));
            } else if (p.size() >= 2 && p[0] == "CHAT_JOINED") {
                auto* e = new ClientEvent();
                e->kind = 2;
                e->text = p[1] + "|" + (p.size() >= 3 ? p[2] : "0") + "|" + (p.size() >= 4 ? p[3] : "0");
                PostMessageW(wnd, WM_NETMSG, 0, reinterpret_cast<LPARAM>(e));
            } else if (p.size() >= 2 && p[0] == "CHAT_DELETED") {
                auto* e = new ClientEvent();
                e->kind = 3;
                e->text = p[1];
                PostMessageW(wnd, WM_NETMSG, 0, reinterpret_cast<LPARAM>(e));
            } else if (p.size() >= 3 && p[0] == "CHAT_RENAMED") {
                auto* e = new ClientEvent();
                e->kind = 4;
                e->text = p[1] + "|" + p[2];
                PostMessageW(wnd, WM_NETMSG, 0, reinterpret_cast<LPARAM>(e));
            }
        }
        connected = false;
        auto* e = new ClientEvent();
        e->kind = 0;
        e->text = "connection closed";
        PostMessageW(wnd, WM_NETMSG, 0, reinterpret_cast<LPARAM>(e));
    }
};

void createClientApp() {
    (new ClientApp())->create();
}

