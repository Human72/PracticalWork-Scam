#include <iostream>
#include <sstream>
#include <vector>
#include <array>
#include <string>
#include <random>
#include <mutex>
#include <algorithm>
#include <cstdlib>
#include "httplib.h"

// ================== КОНСТАНТЫ ==================
const int VALUES[4] = { -3, 1, 5, 9 };
const int MIN_LIMIT = 10;
const int COOLDOWN_DELTA = -8;
const int COOLDOWN_LIMIT_PENALTY = 3;

// ================== СТРУКТУРЫ ==================
struct Modifiers {
    int check = 0;
    int cooldown = 0;
    int suggest = 0;
    int coin = 0;
};

struct GameState {
    int userScore = 0;
    int programScore = 0;
    int userLimit = 30;
    int programLimit = 30;
    bool gameOver = false;
    bool gameStarted = false;
    bool useOptimal = false;
    std::string difficulty = "";
    std::string message = "";
    std::array<int, 3> values{};
    Modifiers modifiers;
    bool suggestPending = false;
};

std::mt19937 rng{ std::random_device{}() };
std::mutex mtx;
GameState state;

// ================== УТИЛИТЫ ==================
int randRange(int lo, int hi) {
    return std::uniform_int_distribution<int>(lo, hi)(rng);
}

void generateValues() {
    for (int i = 0; i < 3; i++) state.values[i] = VALUES[randRange(0, 3)];
}

std::string escapeJson(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '"')       out += "\\\"";
        else if (c == '\\') out += "\\\\";
        else if (c == '\n') out += "\\n";
        else out += c;
    }
    return out;
}

std::string modifiersJson(const Modifiers& m) {
    return "{\"check\":" + std::to_string(m.check) +
        ",\"cooldown\":" + std::to_string(m.cooldown) +
        ",\"suggest\":" + std::to_string(m.suggest) +
        ",\"coin\":" + std::to_string(m.coin) + "}";
}

std::string stateJson() {
    std::ostringstream os;
    os << "{\"userScore\":" << state.userScore
        << ",\"programScore\":" << state.programScore
        << ",\"userLimit\":" << state.userLimit
        << ",\"programLimit\":" << state.programLimit
        << ",\"gameOver\":" << (state.gameOver ? "true" : "false")
        << ",\"gameStarted\":" << (state.gameStarted ? "true" : "false")
        << ",\"useOptimal\":" << (state.useOptimal ? "true" : "false")
        << ",\"suggestPending\":" << (state.suggestPending ? "true" : "false")
        << ",\"difficulty\":\"" << escapeJson(state.difficulty) << "\""
        << ",\"message\":\"" << escapeJson(state.message) << "\""
        << ",\"modifiers\":" << modifiersJson(state.modifiers) << "}";
    return os.str();
}

int extractInt(const std::string& body, const std::string& key, int def) {
    auto pos = body.find("\"" + key + "\"");
    if (pos == std::string::npos) return def;
    auto colon = body.find(':', pos);
    if (colon == std::string::npos) return def;
    try { return std::stoi(body.substr(colon + 1)); }
    catch (...) { return def; }
}

bool extractBool(const std::string& body, const std::string& key, bool def) {
    auto pos = body.find("\"" + key + "\"");
    if (pos == std::string::npos) return def;
    auto colon = body.find(':', pos);
    if (colon == std::string::npos) return def;
    auto val = body.substr(colon + 1, 10);
    if (val.find("true") != std::string::npos) return true;
    if (val.find("false") != std::string::npos) return false;
    return def;
}

std::string extractString(const std::string& body, const std::string& key, const std::string& def) {
    auto pos = body.find("\"" + key + "\"");
    if (pos == std::string::npos) return def;
    auto colon = body.find(':', pos);
    if (colon == std::string::npos) return def;
    auto q1 = body.find('"', colon);
    if (q1 == std::string::npos) return def;
    auto q2 = body.find('"', q1 + 1);
    if (q2 == std::string::npos) return def;
    return body.substr(q1 + 1, q2 - q1 - 1);
}

// ================== ЛОГИКА ==================
int chooseProgramSlot(const std::vector<int>& remaining) {
    if (state.useOptimal && randRange(0, 1) == 1) {
        int a = remaining[0], b = remaining[1];
        int valA = state.values[a], valB = state.values[b];
        bool safeA = (state.programScore + valA <= state.programLimit);
        bool safeB = (state.programScore + valB <= state.programLimit);
        if (safeA && safeB) return (valA <= valB) ? a : b;
        if (safeA) return a;
        if (safeB) return b;
        return (valA <= valB) ? a : b;
    }
    return remaining[randRange(0, (int)remaining.size() - 1)];
}

// ================== MAIN ==================
int main() {
    system("chcp 65001");
    httplib::Server svr;

    // --- Статика: index.html и file.css отдаются с диска ---

  auto sendFile = [](const std::string& path, const std::string& type, httplib::Response& res) {
    std::ifstream f(path, std::ios::binary);
    if (!f) { res.status = 404; return; }
    std::ostringstream ss;
    ss << f.rdbuf();
    res.set_content(ss.str(), type);
};

svr.Get("/", [&](const httplib::Request&, httplib::Response& res) { sendFile("index.html", "text/html; charset=utf-8", res); });
svr.Get("/index.html", [&](const httplib::Request&, httplib::Response& res) { sendFile("index.html", "text/html; charset=utf-8", res); });
svr.Get("/game.html", [&](const httplib::Request&, httplib::Response& res) { sendFile("game.html", "text/html; charset=utf-8", res); });
svr.Get("/file.css", [&](const httplib::Request&, httplib::Response& res) { sendFile("file.css", "text/css; charset=utf-8", res); });

    svr.Get("/api/state", [](const httplib::Request&, httplib::Response& res) {
        std::lock_guard<std::mutex> lk(mtx);
        res.set_content(stateJson(), "application/json; charset=utf-8");
        });

    // --- Сложность ---
    svr.Post("/api/difficulty", [](const httplib::Request& req, httplib::Response& res) {
        std::lock_guard<std::mutex> lk(mtx);
        std::string level = extractString(req.body, "level", "");
        std::string diffName;

        if (level == "easy") { state.userLimit = 30; state.programLimit = 15; state.useOptimal = false; diffName = "Лёгкий"; }
        else if (level == "medium") { state.userLimit = 30; state.programLimit = 30; state.useOptimal = false; diffName = "Средний"; }
        else if (level == "hard") { state.userLimit = 30; state.programLimit = 45; state.useOptimal = true; diffName = "Сложный"; }
        else if (level == "custom") {
            int ul = extractInt(req.body, "userLimit", 30);
            int pl = extractInt(req.body, "programLimit", 30);
            if (ul < MIN_LIMIT || pl < MIN_LIMIT) {
                res.status = 400;
                res.set_content("{\"error\":\"Лимит должен быть не меньше 10\"}", "application/json; charset=utf-8");
                return;
            }
            state.userLimit = ul; state.programLimit = pl;
            state.useOptimal = extractBool(req.body, "useOptimal", false);
            diffName = "Пользовательский";
        }
        else {
            res.status = 400;
            res.set_content("{\"error\":\"Неизвестный уровень сложности\"}", "application/json; charset=utf-8");
            return;
        }

        state.userScore = 0; state.programScore = 0;
        state.gameOver = false; state.gameStarted = true;
        state.difficulty = diffName;
        state.message = "Выберите один из трёх вопросов";
        state.modifiers = Modifiers{};
        state.suggestPending = false;
        generateValues();

        res.set_content(stateJson(), "application/json; charset=utf-8");
        });

    // --- Активация: Проверка (инспекция ячейки) ---
    svr.Post("/api/modifier/check", [](const httplib::Request& req, httplib::Response& res) {
        std::lock_guard<std::mutex> lk(mtx);
        if (!state.gameStarted || state.gameOver) { res.status = 400; res.set_content("{\"error\":\"Игра не активна\"}", "application/json"); return; }
        if (state.modifiers.check <= 0) { res.status = 400; res.set_content("{\"error\":\"Нет проверок\"}", "application/json"); return; }

        int slot = extractInt(req.body, "slot", 0);
        if (slot < 1 || slot > 3) { res.status = 400; res.set_content("{\"error\":\"Некорректная ячейка\"}", "application/json"); return; }

        state.modifiers.check--;
        int idx = slot - 1;
        int val = state.values[idx];
        int extraSlot = 0, extraVal = 0;

        if (state.userScore >= 10 && randRange(0, 99) < 30) {
            std::vector<int> others;
            for (int i = 0; i < 3; i++) if (i != idx) others.push_back(i);
            int pick = others[randRange(0, 1)];
            extraSlot = pick + 1;
            extraVal = state.values[pick];
        }

        std::ostringstream os;
        os << "{\"slot\":" << slot << ",\"value\":" << val
            << ",\"extraSlot\":" << extraSlot << ",\"extraValue\":" << extraVal
            << ",\"modifiers\":" << modifiersJson(state.modifiers) << "}";
        res.set_content(os.str(), "application/json; charset=utf-8");
        });

    // --- Активация: Охлаждение ---
    svr.Post("/api/modifier/cooldown", [](const httplib::Request&, httplib::Response& res) {
        std::lock_guard<std::mutex> lk(mtx);
        if (!state.gameStarted || state.gameOver) { res.status = 400; res.set_content("{\"error\":\"Игра не активна\"}", "application/json"); return; }
        if (state.modifiers.cooldown <= 0) { res.status = 400; res.set_content("{\"error\":\"Нет охлаждений\"}", "application/json"); return; }

        state.modifiers.cooldown--;
        state.userScore = std::max(0, state.userScore + COOLDOWN_DELTA);
        state.userLimit -= COOLDOWN_LIMIT_PENALTY;

        std::string result = "continue";
        if (state.userLimit < MIN_LIMIT) {
            state.gameOver = true;
            state.message = "Вы проиграли! Лимит стал меньше 10";
            result = "lose";
        }
        else {
            state.message = "Охлаждение: счёт -8, лимит -3";
        }

        std::ostringstream os;
        os << "{\"userScore\":" << state.userScore
            << ",\"userLimit\":" << state.userLimit
            << ",\"gameOver\":" << (state.gameOver ? "true" : "false")
            << ",\"result\":\"" << result << "\""
            << ",\"message\":\"" << escapeJson(state.message) << "\""
            << ",\"modifiers\":" << modifiersJson(state.modifiers) << "}";
        res.set_content(os.str(), "application/json; charset=utf-8");
        });

    // --- Активация: Внушение ---
    svr.Post("/api/modifier/suggest", [](const httplib::Request&, httplib::Response& res) {
        std::lock_guard<std::mutex> lk(mtx);
        if (!state.gameStarted || state.gameOver) { res.status = 400; res.set_content("{\"error\":\"Игра не активна\"}", "application/json"); return; }
        if (state.modifiers.suggest <= 0) { res.status = 400; res.set_content("{\"error\":\"Нет внушений\"}", "application/json"); return; }
        if (state.suggestPending) { res.status = 400; res.set_content("{\"error\":\"Внушение уже активно\"}", "application/json"); return; }

        state.modifiers.suggest--;
        state.suggestPending = true;
        state.message = "Внушение активно: программа возьмёт обе оставшиеся ячейки (шанс " +
            std::string(state.userScore >= 15 ? "100%" : "50%") + ")";
        res.set_content(stateJson(), "application/json; charset=utf-8");
        });

    // --- Ход игрока ---
    svr.Post("/api/pick", [](const httplib::Request& req, httplib::Response& res) {
        std::lock_guard<std::mutex> lk(mtx);
        if (!state.gameStarted) { res.status = 400; res.set_content("{\"error\":\"Сначала выберите сложность\"}", "application/json"); return; }
        if (state.gameOver) { res.status = 400; res.set_content("{\"error\":\"Игра окончена\"}", "application/json"); return; }

        int slot = extractInt(req.body, "slot", 0);
        if (slot < 1 || slot > 3) { res.status = 400; res.set_content("{\"error\":\"Некорректная ячейка\"}", "application/json"); return; }

        bool coinActive = extractBool(req.body, "coinActive", false);
        int coinTarget = extractInt(req.body, "coinTarget", 0);

        std::string extraMsg = "";

        // --- Монета ---
        if (coinActive) {
            if (state.modifiers.coin <= 0) {
                res.status = 400;
                res.set_content("{\"error\":\"Нет монет\"}", "application/json; charset=utf-8");
                return;
            }
            state.modifiers.coin--;
            int idx = slot - 1;
            int newVal;
            if (state.userScore >= 10 && (coinTarget == -3 || coinTarget == 9)) {
                int other = (coinTarget == -3) ? 9 : -3;
                newVal = (randRange(0, 99) < 75) ? coinTarget : other;
            }
            else {
                newVal = (randRange(0, 1) == 0) ? -3 : 9;
            }
            state.values[idx] = newVal;
            extraMsg = " [Монета: ячейка " + std::to_string(slot) + " стала " + std::to_string(newVal) + "]";
        }

        // --- Ход пользователя ---
        int userIdx = slot - 1;
        int userVal = state.values[userIdx];
        state.userScore = std::max(0, state.userScore + userVal);

        // --- Ход программы ---
        std::vector<int> remaining;
        for (int i = 0; i < 3; i++) if (i != userIdx) remaining.push_back(i);

        int progIdx = 0, progVal = 0;
        int progIdx2 = 0, progVal2 = 0;
        std::string progNote = "";

        bool suggestFires = false;
        if (state.suggestPending) {
            int chance = (state.userScore >= 15) ? 100 : 50;
            if (randRange(0, 99) < chance) suggestFires = true;
            state.suggestPending = false;
        }

        if (suggestFires && remaining.size() == 2) {
            progIdx = remaining[0];
            progIdx2 = remaining[1];
            progVal2 = state.values[progIdx2];
            int v1 = state.values[progIdx];
            progVal = v1 + progVal2;
            state.programScore = std::max(0, state.programScore + progVal);
            progNote = " [Внушение: программа взяла " + std::to_string(v1) + " + " +
                std::to_string(progVal2) + " = " + std::to_string(progVal) + "]";
        }
        else {
            progIdx = chooseProgramSlot(remaining);
            progVal = state.values[progIdx];
            state.programScore = std::max(0, state.programScore + progVal);
        }

        // --- Проверка конца игры ---
        bool userOver = state.userScore > state.userLimit;
        bool progOver = state.programScore > state.programLimit;
        std::string result = "continue";

        if (userOver && progOver) {
            state.gameOver = true; result = "draw";
            state.message = "Ничья! Оба превысили свой лимит" + extraMsg + progNote;
        }
        else if (userOver) {
            state.gameOver = true; result = "lose";
            state.message = "Вы проиграли! Ваш счётчик превысил лимит " +
                std::to_string(state.userLimit) + extraMsg + progNote;
        }
        else if (progOver) {
            state.gameOver = true; result = "win";
            state.message = "Вы выиграли! Счётчик программы превысил лимит " +
                std::to_string(state.programLimit) + extraMsg + progNote;
        }
        else {
            std::ostringstream m;
            m << "Вы получили " << userVal << " (ячейка " << slot << "). ";
            if (suggestFires) m << "Программа взяла " << progVal << " (" << (progIdx + 1) << " и " << (progIdx2 + 1) << ").";
            else m << "Программа получила " << progVal << " (ячейка " << (progIdx + 1) << ").";
            m << extraMsg << progNote;
            state.message = m.str();
        }

        // --- Случайный модификатор (25%) ---
        bool gotModifier = false;
        std::string newModName = "";
        if (!state.gameOver && randRange(0, 99) < 25) {
            int r = randRange(0, 3);
            switch (r) {
            case 0: state.modifiers.check++;    newModName = "Проверка"; break;
            case 1: state.modifiers.cooldown++; newModName = "Охлаждение"; break;
            case 2: state.modifiers.suggest++;  newModName = "Внушение"; break;
            case 3: state.modifiers.coin++;     newModName = "Монета"; break;
            }
            gotModifier = true;
            state.message += " Получен модификатор: " + newModName + "!";
        }

        // --- Ответ ---
        std::ostringstream os;
        os << "{"
            << "\"userScore\":" << state.userScore
            << ",\"programScore\":" << state.programScore
            << ",\"userLimit\":" << state.userLimit
            << ",\"programLimit\":" << state.programLimit
            << ",\"gameOver\":" << (state.gameOver ? "true" : "false")
            << ",\"result\":\"" << result << "\""
            << ",\"message\":\"" << escapeJson(state.message) << "\""
            << ",\"userPick\":" << slot
            << ",\"userVal\":" << userVal
            << ",\"programPick\":" << (progIdx + 1)
            << ",\"programVal\":" << progVal;
        if (progIdx2 > 0) {
            os << ",\"programPick2\":" << (progIdx2 + 1)
                << ",\"programVal2\":" << progVal2;
        }
        os << ",\"gotModifier\":" << (gotModifier ? "true" : "false")
            << ",\"modifiers\":" << modifiersJson(state.modifiers) << "}";
        res.set_content(os.str(), "application/json; charset=utf-8");

        if (!state.gameOver) generateValues();
        });

    std::cout << "Сервер запущен: http://localhost:8080\n";
#ifdef _WIN32
    std::system("start \"\" http://localhost:8080");
#elif __APPLE__
    std::system("open http://localhost:8080");
#else
    std::system("xdg-open http://localhost:8080 2>/dev/null &");
#endif

    svr.listen("0.0.0.0", 8080);
    return 0;
}
