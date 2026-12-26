#include <iostream>
#include <string>
#include <sstream>
#include <vector>
#include <map>
#include <set>
#include <cctype>
#include <algorithm>
#include <cstdlib>
#include <ctime>

#ifdef __EMSCRIPTEN__
#include <emscripten/bind.h>
#endif

using namespace std;

enum class InputMode {
    None,
    IntVar,
    IntArray,
    SingleChar,
    CharArray
};

struct Node {
    string lastFunction;
    string returnVariable;
    int returnLine;
    Node* next;
};

struct FunctionEntry {
    string name;
    int line;
    int parameters;
};

struct SwitchFrame {
    int targetValue;
    bool matched;
    bool inActiveBranch;
};

struct IrisRuntime {
    vector<string> lines;
    vector<FunctionEntry> functions;
    map<string, int> variables;
    map<string, string> arrayAliases;
    set<string> unscopedVars;
    map<string, string> virtualModules;
    set<string> importedModules;
    vector<SwitchFrame> switchStack;

    int lineIndex = 0;
    bool execution = false;
    bool aborted = false;
    bool finished = true;
    bool waitingForInput = false;
    InputMode inputMode = InputMode::None;
    string pendingVarName = "";
    int pendingArrIndex = 0;
    bool colorOpen = false;
    string currentColorHex = "";
    string currentFunction = "main";
    Node* head = nullptr;
    ostringstream output;

    void reset() {
        clearStack();
        lines.clear();
        functions.clear();
        variables.clear();
        arrayAliases.clear();
        unscopedVars.clear();
        importedModules.clear();
        switchStack.clear();
        lineIndex = 0;
        execution = false;
        aborted = false;
        finished = true;
        waitingForInput = false;
        inputMode = InputMode::None;
        pendingVarName.clear();
        pendingArrIndex = 0;
        colorOpen = false;
        currentColorHex.clear();
        currentFunction = "main";
        output.str("");
        output.clear();
        head = new Node{"main", "", -1, nullptr};
    }

    void clearStack() {
        while (head != nullptr) {
            Node* old = head;
            head = head->next;
            delete old;
        }
    }

    ~IrisRuntime() {
        clearStack();
    }
};

static IrisRuntime g_rt;

static string toLower(string s) {
    for (char& ch : s) {
        ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

static string trim(const string& str) {
    auto start = find_if(str.begin(), str.end(), [](unsigned char ch) {
        return !isspace(ch);
    });
    if (start == str.end()) {
        return "";
    }
    auto end = find_if(str.rbegin(), str.rend(), [](unsigned char ch) {
        return !isspace(ch);
    }).base();
    return string(start, end);
}

static vector<string> splitWords(const string& line) {
    vector<string> tokens;
    istringstream iss(line);
    string word;
    while (iss >> word) {
        tokens.push_back(word);
    }
    return tokens;
}

static bool isNumber(const string& s) {
    if (s.empty()) return false;
    size_t i = 0;
    if (s[0] == '-' || s[0] == '+') {
        if (s.size() == 1) return false;
        i = 1;
    }
    for (; i < s.size(); ++i) {
        if (!isdigit(static_cast<unsigned char>(s[i]))) {
            return false;
        }
    }
    return true;
}

static string stripAmpersand(const string& s) {
    if (!s.empty() && s[0] == '&') {
        return s.substr(1);
    }
    return s;
}

static void appendEscaped(ostringstream& out, const string& text) {
    for (char ch : text) {
        switch (ch) {
            case '&': out << "&amp;"; break;
            case '<': out << "&lt;"; break;
            case '>': out << "&gt;"; break;
            case '"': out << "&quot;"; break;
            default: out << ch; break;
        }
    }
}

static string cssColor(const string& color) {
    string c = toLower(color);
    if (c == "black") return "#1e293b";
    if (c == "red") return "#ef4444";
    if (c == "green") return "#22c55e";
    if (c == "yellow") return "#eab308";
    if (c == "blue") return "#3b82f6";
    if (c == "magenta") return "#d946ef";
    if (c == "cyan") return "#22d3ee";
    if (c == "white") return "#f8fafc";
    if (c == "bright_red") return "#f87171";
    if (c == "bright_green") return "#4ade80";
    if (c == "bright_yellow") return "#facc15";
    if (c == "bright_blue") return "#60a5fa";
    return "";
}

static void applyColor(IrisRuntime& rt, const string& color) {
    string c = toLower(color);
    if (rt.colorOpen) {
        rt.output << "</span>";
        rt.colorOpen = false;
    }
    rt.currentColorHex.clear();
    if (c == "reset") {
        return;
    }
    string hex = cssColor(c);
    if (!hex.empty()) {
        rt.output << "<span style=\"color:" << hex << "\">";
        rt.currentColorHex = hex;
        rt.colorOpen = true;
    }
}

static void closeColorIfOpen(IrisRuntime& rt) {
    if (rt.colorOpen) {
        rt.output << "</span>";
        rt.colorOpen = false;
    }
    rt.currentColorHex.clear();
}

static string makeScopedKey(const IrisRuntime& rt, const string& varName) {
    string clean = stripAmpersand(varName);
    if (rt.unscopedVars.count(clean)) {
        return clean;
    }
    return rt.currentFunction + ":" + clean;
}

static bool hasArrayEntries(const IrisRuntime& rt, const string& baseName) {
    if (baseName.empty()) return false;
    auto it = rt.variables.lower_bound(baseName + " ");
    if (it == rt.variables.end()) return false;
    return it->first.rfind(baseName + " ", 0) == 0;
}

static string resolveArrayBaseName(const IrisRuntime& rt, const string& arrName) {
    string clean = stripAmpersand(arrName);
    if (rt.unscopedVars.count(clean)) {
        return clean;
    }

    string scoped = rt.currentFunction + ":" + clean;
    auto it = rt.arrayAliases.find(scoped);
    if (it != rt.arrayAliases.end()) {
        const string& aliased = it->second;
        if (hasArrayEntries(rt, aliased)) {
            return aliased;
        }
        if (hasArrayEntries(rt, clean)) {
            return clean;
        }
        return aliased;
    }

    auto itUnscoped = rt.arrayAliases.find(clean);
    if (itUnscoped != rt.arrayAliases.end()) {
        return itUnscoped->second;
    }

    if (hasArrayEntries(rt, clean)) {
        return clean;
    }

    return scoped;
}

static int getVarValue(const IrisRuntime& rt, const string& name) {
    string clean = stripAmpersand(name);
    string scoped = makeScopedKey(rt, clean);
    auto it = rt.variables.find(scoped);
    if (it != rt.variables.end()) {
        return it->second;
    }
    auto itPlain = rt.variables.find(clean);
    if (itPlain != rt.variables.end()) {
        return itPlain->second;
    }
    return 0;
}

static void setVarValue(IrisRuntime& rt, const string& name, int value) {
    string scoped = makeScopedKey(rt, name);
    rt.variables[scoped] = value;
}

static string resolveValue(const IrisRuntime& rt, const string& token) {
    if (token.size() >= 2 && token.front() == '[' && token.back() == ']') {
        string inner = token.substr(1, token.size() - 2);
        if (isNumber(inner)) {
            return inner;
        }
        return to_string(getVarValue(rt, inner));
    }
    return token;
}

static string resolveCharValue(const IrisRuntime& rt, const string& token) {
    if (token.size() >= 2 && token.front() == '{' && token.back() == '}') {
        string inner = token.substr(1, token.size() - 2);
        int code = 0;
        if (isNumber(inner)) {
            code = stoi(inner);
        } else {
            code = getVarValue(rt, inner);
        }
        return string(1, static_cast<char>(code));
    }
    return token;
}

static string buildPrintText(const IrisRuntime& rt, const string& rawLine, const string& keyword) {
    size_t pos = toLower(rawLine).find(toLower(keyword));
    if (pos == string::npos) return "";
    string rest = rawLine.substr(pos + keyword.size());
    if (!rest.empty() && isspace(static_cast<unsigned char>(rest[0]))) {
        rest.erase(0, 1);
    }

    string result;
    for (size_t i = 0; i < rest.size(); ++i) {
        if (rest[i] == '#' && i + 1 < rest.size()) {
            char code = rest[i + 1];
            if (code == '#') {
                result += '#';
                ++i;
                continue;
            }
            if (code == 'n') {
                result += '\n';
                ++i;
                continue;
            }
            if (code == 'b') {
                result += '\b';
                ++i;
                continue;
            }
            if (code == 'a') {
                result += '\a';
                ++i;
                continue;
            }
            if (code == 't') {
                result += '\t';
                ++i;
                continue;
            }
            if (code == '[') {
                result += '[';
                ++i;
                continue;
            }
            if (code == ']') {
                result += ']';
                ++i;
                continue;
            }
            if (code == '{') {
                result += '{';
                ++i;
                continue;
            }
            if (code == '}') {
                result += '}';
                ++i;
                continue;
            }
        }

        if (rest[i] == '[') {
            size_t closePos = rest.find(']', i + 1);
            if (closePos != string::npos) {
                string inside = rest.substr(i + 1, closePos - i - 1);
                result += resolveValue(rt, "[" + inside + "]");
                i = closePos;
                continue;
            }
        }

        if (rest[i] == '{') {
            size_t closePos = rest.find('}', i + 1);
            if (closePos != string::npos) {
                string inside = rest.substr(i + 1, closePos - i - 1);
                result += resolveCharValue(rt, "{" + inside + "}");
                i = closePos;
                continue;
            }
        }

        result += rest[i];
    }

    return result;
}

static int evalSimpleNumber(const IrisRuntime& rt, const string& token) {
    string resolved = resolveValue(rt, token);
    if (isNumber(resolved)) {
        return stoi(resolved);
    }
    return getVarValue(rt, resolved);
}

static bool evalComparison(const IrisRuntime& rt, const vector<string>& tokens, size_t startIdx, size_t endIdx) {
    if (endIdx <= startIdx) return false;
    if (endIdx - startIdx == 1) {
        return evalSimpleNumber(rt, tokens[startIdx]) != 0;
    }
    if (endIdx - startIdx >= 3) {
        int left = evalSimpleNumber(rt, tokens[startIdx]);
        string op = toLower(tokens[startIdx + 1]);
        int right = evalSimpleNumber(rt, tokens[startIdx + 2]);

        if (op == "equal") return left == right;
        if (op == "not_equal") return left != right;
        if (op == "greater") return left > right;
        if (op == "less") return left < right;
        if (op == "greater_equal") return left >= right;
        if (op == "less_equal") return left <= right;
    }
    return evalSimpleNumber(rt, tokens[startIdx]) != 0;
}

static bool evalCondition(const IrisRuntime& rt, const vector<string>& tokens, size_t startIdx) {
    if (startIdx >= tokens.size()) return false;

    size_t logicPos = tokens.size();
    string logicOp = "";
    for (size_t i = startIdx; i < tokens.size(); ++i) {
        string low = toLower(tokens[i]);
        if (low == "and" || low == "or" || low == "xor") {
            logicPos = i;
            logicOp = low;
            break;
        }
    }

    if (logicPos == tokens.size()) {
        return evalComparison(rt, tokens, startIdx, tokens.size());
    }

    bool lhs = evalComparison(rt, tokens, startIdx, logicPos);
    bool rhs = evalComparison(rt, tokens, logicPos + 1, tokens.size());

    if (logicOp == "and") return lhs && rhs;
    if (logicOp == "or") return lhs || rhs;
    if (logicOp == "xor") return lhs != rhs;
    return false;
}

static int findMatchingBlockEnd(const vector<string>& lines, int startLine, const string& openKw, const string& closeKw) {
    int depth = 1;
    for (int i = startLine + 1; i < static_cast<int>(lines.size()); ++i) {
        vector<string> t = splitWords(lines[i]);
        if (t.empty()) continue;
        string w = toLower(t[0]);
        if (w == openKw) {
            ++depth;
        } else if (w == closeKw) {
            --depth;
            if (depth == 0) {
                return i;
            }
        }
    }
    return static_cast<int>(lines.size());
}

static int findWhenBranchTarget(const vector<string>& lines, int whenLine) {
    int depth = 1;
    for (int i = whenLine + 1; i < static_cast<int>(lines.size()); ++i) {
        vector<string> t = splitWords(lines[i]);
        if (t.empty()) continue;
        string w = toLower(t[0]);
        if (w == "when") {
            ++depth;
        } else if (w == "end") {
            --depth;
            if (depth == 0) {
                return i;
            }
        } else if (w == "otherwise" && depth == 1) {
            return i + 1;
        }
    }
    return static_cast<int>(lines.size());
}

static int findLoopEnd(const vector<string>& lines, int whileLine) {
    int depth = 1;
    for (int i = whileLine + 1; i < static_cast<int>(lines.size()); ++i) {
        vector<string> t = splitWords(lines[i]);
        if (t.empty()) continue;
        string w = toLower(t[0]);
        if (w == "while") {
            ++depth;
        } else if (w == "repeat") {
            --depth;
            if (depth == 0) {
                return i;
            }
        }
    }
    return static_cast<int>(lines.size());
}

static int findMatchingWhileStart(const vector<string>& lines, int repeatLine) {
    int depth = 1;
    for (int i = repeatLine - 1; i >= 0; --i) {
        vector<string> t = splitWords(lines[i]);
        if (t.empty()) continue;
        string w = toLower(t[0]);
        if (w == "repeat") {
            ++depth;
        } else if (w == "while") {
            --depth;
            if (depth == 0) {
                return i;
            }
        }
    }
    return -1;
}

static int findSwitchEnd(const vector<string>& lines, int switchLine) {
    int depth = 1;
    for (int i = switchLine + 1; i < static_cast<int>(lines.size()); ++i) {
        vector<string> t = splitWords(lines[i]);
        if (t.empty()) continue;
        string w = toLower(t[0]);
        if (w == "switch") {
            ++depth;
        } else if (w == "conclude") {
            --depth;
            if (depth == 0) {
                return i;
            }
        }
    }
    return static_cast<int>(lines.size());
}

static int findFunctionLine(const IrisRuntime& rt, const string& funcName) {
    for (const auto& fn : rt.functions) {
        if (fn.name == funcName) {
            return fn.line;
        }
    }
    return -1;
}

static vector<string> parseLinesFromString(const string& source) {
    vector<string> parsed;
    istringstream iss(source);
    string rawLine;
    while (getline(iss, rawLine)) {
        if (!rawLine.empty() && rawLine.back() == '\r') {
            rawLine.pop_back();
        }
        string t = trim(rawLine);
        if (t.empty()) continue;
        if (!t.empty() && t[0] == '%') continue;
        parsed.push_back(t);
    }
    return parsed;
}

static string getModuleFileKey(const string& importSpec) {
    vector<string> parts;
    stringstream ss(importSpec);
    string item;
    while (getline(ss, item, '.')) {
        if (!item.empty()) {
            parts.push_back(item);
        }
    }
    if (parts.size() < 2) return "";
    string root = toLower(parts[0]);
    if (root != "home" && root != "iris") return "";

    string path = root;
    for (size_t i = 1; i + 1 < parts.size(); ++i) {
        path += "/" + parts[i];
    }
    path += "/" + parts.back() + ".iris";
    return path;
}

static string expandImportsInSource(const string& source, const map<string, string>& virtualModules, set<string>& visited) {
    vector<string> rawLines;
    istringstream iss(source);
    string line;
    while (getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        rawLines.push_back(line);
    }

    ostringstream prepended;
    ostringstream remaining;

    for (const auto& l : rawLines) {
        string t = trim(l);
        vector<string> words = splitWords(t);
        if (words.size() == 2 && toLower(words[0]) == "import") {
            string key = getModuleFileKey(words[1]);
            auto it = virtualModules.find(key);
            if (!key.empty() && it != virtualModules.end()) {
                if (visited.find(key) == visited.end()) {
                    visited.insert(key);
                    prepended << expandImportsInSource(it->second, virtualModules, visited) << "\n";
                }
                continue;
            }
        }
        remaining << l << "\n";
    }

    return prepended.str() + remaining.str();
}

static void indexFunctions(IrisRuntime& rt) {
    rt.functions.clear();
    for (int i = 0; i < static_cast<int>(rt.lines.size()); ++i) {
        vector<string> t = splitWords(rt.lines[i]);
        if (t.size() >= 2 && toLower(t[0]) == "prism") {
            string fnName = t[1];
            int paramCount = static_cast<int>(t.size()) - 2;
            rt.functions.push_back(FunctionEntry{fnName, i, paramCount});
        }
    }
}

static void pushCallFrame(IrisRuntime& rt, const string& callerFunc, const string& retVar, int retLine) {
    Node* n = new Node{callerFunc, retVar, retLine, rt.head};
    rt.head = n;
}

static bool popCallFrame(IrisRuntime& rt, string& outCallerFunc, string& outRetVar, int& outRetLine) {
    if (rt.head == nullptr || rt.head->returnLine < 0) {
        return false;
    }
    Node* top = rt.head;
    outCallerFunc = top->lastFunction;
    outRetVar = top->returnVariable;
    outRetLine = top->returnLine;
    rt.head = top->next;
    delete top;
    return true;
}

static void bindCallArguments(
    IrisRuntime& rt,
    const string& callerFunc,
    const string& targetFunc,
    const vector<string>& tokens,
    size_t argStartIdx
) {
    int fnLine = findFunctionLine(rt, targetFunc);
    if (fnLine < 0) return;

    string savedFunc = rt.currentFunction;
    rt.currentFunction = callerFunc;

    vector<string> defTokens = splitWords(rt.lines[fnLine]);
    size_t maxParams = defTokens.size() > 2 ? defTokens.size() - 2 : 0;

    for (size_t p = 0; p < maxParams; ++p) {
        string rawParam = defTokens[2 + p];
        bool isRefParam = !rawParam.empty() && rawParam[0] == '&';
        string paramName = stripAmpersand(rawParam);
        string scopedParamKey = targetFunc + ":" + paramName;

        if (argStartIdx + p < tokens.size()) {
            string argTok = tokens[argStartIdx + p];
            int evaluatedArg = evalSimpleNumber(rt, argTok);

            if (isRefParam) {
                string cleanArg = stripAmpersand(argTok);
                string callerScoped = callerFunc + ":" + cleanArg;
                string resolvedBase = cleanArg;
                if (rt.unscopedVars.count(cleanArg) || hasArrayEntries(rt, cleanArg)) {
                    resolvedBase = cleanArg;
                } else if (rt.arrayAliases.count(callerScoped)) {
                    resolvedBase = rt.arrayAliases[callerScoped];
                } else if (hasArrayEntries(rt, callerScoped) || rt.variables.count(callerScoped)) {
                    resolvedBase = callerScoped;
                } else if (rt.variables.count(cleanArg)) {
                    resolvedBase = cleanArg;
                } else {
                    resolvedBase = callerScoped;
                }
                rt.arrayAliases[scopedParamKey] = resolvedBase;
                rt.variables[scopedParamKey] = evaluatedArg;
            } else {
                rt.arrayAliases.erase(scopedParamKey);
                rt.variables[scopedParamKey] = evaluatedArg;
            }
        } else {
            rt.arrayAliases.erase(scopedParamKey);
            rt.variables[scopedParamKey] = 0;
        }
    }

    rt.currentFunction = savedFunc;
}

static void failRuntime(IrisRuntime& rt, const string& message) {
    closeColorIfOpen(rt);
    rt.output << "\n<span style=\"color:#f87171\">Runtime error: ";
    appendEscaped(rt.output, message);
    rt.output << "</span>\n";
    rt.execution = false;
    rt.aborted = true;
    rt.finished = true;
    rt.waitingForInput = false;
}

static void runLoopUntilPauseOrEnd(IrisRuntime& rt) {
    while (!rt.finished && !rt.waitingForInput && rt.lineIndex < static_cast<int>(rt.lines.size())) {
        string currentLine = rt.lines[rt.lineIndex];
        vector<string> t = splitWords(currentLine);
        if (t.empty()) {
            ++rt.lineIndex;
            continue;
        }

        string cmd = toLower(t[0]);

        if (!rt.execution) {
            if (cmd == "open") {
                rt.execution = true;
                ++rt.lineIndex;
                continue;
            }
            ++rt.lineIndex;
            continue;
        }

        if (cmd == "close") {
            closeColorIfOpen(rt);
            rt.execution = false;
            rt.finished = true;
            break;
        }

        if (cmd == "prism") {
            int endPrism = static_cast<int>(rt.lines.size());
            for (int i = rt.lineIndex + 1; i < static_cast<int>(rt.lines.size()); ++i) {
                vector<string> nextT = splitWords(rt.lines[i]);
                if (nextT.empty()) continue;
                string nw = toLower(nextT[0]);
                if (nw == "return" || nw == "back" || nw == "prism") {
                    endPrism = (nw == "prism") ? i : i + 1;
                    break;
                }
            }
            rt.lineIndex = endPrism;
            continue;
        }

        if (cmd == "show") {
            string txt = buildPrintText(rt, currentLine, "show");
            appendEscaped(rt.output, txt);
            ++rt.lineIndex;
            continue;
        }

        if (cmd == "showln") {
            string txt = buildPrintText(rt, currentLine, "showln");
            appendEscaped(rt.output, txt);
            rt.output << "\n";
            ++rt.lineIndex;
            continue;
        }

        if (cmd == "showin") {
            string txt = buildPrintText(rt, currentLine, "showin");
            appendEscaped(rt.output, txt);
            rt.output << " ";
            ++rt.lineIndex;
            continue;
        }

        if (cmd == "newline") {
            rt.output << "\n";
            ++rt.lineIndex;
            continue;
        }

        if (cmd == "clear") {
            rt.output.str("");
            rt.output.clear();
            rt.colorOpen = false;
            if (!rt.currentColorHex.empty()) {
                rt.output << "<span style=\"color:" << rt.currentColorHex << "\">";
                rt.colorOpen = true;
            }
            ++rt.lineIndex;
            continue;
        }

        if (cmd == "color") {
            if (t.size() >= 2) {
                applyColor(rt, t[1]);
            }
            ++rt.lineIndex;
            continue;
        }

        if (cmd == "pause") {
            ++rt.lineIndex;
            continue;
        }

        if (cmd == "capture") {
            if (t.size() < 2) {
                failRuntime(rt, "capture requires a variable name");
                break;
            }
            rt.pendingVarName = t[1];
            rt.inputMode = InputMode::IntVar;
            rt.waitingForInput = true;
            ++rt.lineIndex;
            break;
        }

        if (cmd == "capture_arr") {
            if (t.size() < 3) {
                failRuntime(rt, "capture_arr requires an array name and an index");
                break;
            }
            rt.pendingVarName = resolveArrayBaseName(rt, t[1]);
            rt.pendingArrIndex = evalSimpleNumber(rt, t[2]);
            rt.inputMode = InputMode::IntArray;
            rt.waitingForInput = true;
            ++rt.lineIndex;
            break;
        }

        if (cmd == "read") {
            if (t.size() < 2) {
                failRuntime(rt, "read requires a variable name");
                break;
            }
            rt.pendingVarName = t[1];
            rt.inputMode = InputMode::SingleChar;
            rt.waitingForInput = true;
            ++rt.lineIndex;
            break;
        }

        if (cmd == "read_arr") {
            if (t.size() < 2) {
                failRuntime(rt, "read_arr requires an array name");
                break;
            }
            rt.pendingVarName = resolveArrayBaseName(rt, t[1]);
            rt.pendingArrIndex = 0;
            rt.inputMode = InputMode::CharArray;
            rt.waitingForInput = true;
            ++rt.lineIndex;
            break;
        }

        if (cmd == "put") {
            if (t.size() < 3) {
                failRuntime(rt, "put requires destination and source");
                break;
            }
            if (isNumber(t[1])) {
                failRuntime(rt, "put destination cannot be a number");
                break;
            }
            int val = evalSimpleNumber(rt, t[2]);
            setVarValue(rt, t[1], val);
            ++rt.lineIndex;
            continue;
        }

        if (cmd == "add" || cmd == "subtract" || cmd == "multiply" || cmd == "divide" || cmd == "modulo") {
            if (t.size() < 3) {
                failRuntime(rt, cmd + " requires two arguments");
                break;
            }
            if (isNumber(t[1])) {
                failRuntime(rt, cmd + " target cannot be a number");
                break;
            }
            int cur = getVarValue(rt, t[1]);
            int rhs = evalSimpleNumber(rt, t[2]);
            if (cmd == "add") cur += rhs;
            else if (cmd == "subtract") cur -= rhs;
            else if (cmd == "multiply") cur *= rhs;
            else if (cmd == "divide") {
                if (rhs == 0) {
                    failRuntime(rt, "division by zero");
                    break;
                }
                cur /= rhs;
            } else if (cmd == "modulo") {
                if (rhs == 0) {
                    failRuntime(rt, "modulo by zero");
                    break;
                }
                cur %= rhs;
            }
            setVarValue(rt, t[1], cur);
            ++rt.lineIndex;
            continue;
        }

        if (cmd == "increment" || cmd == "decrement") {
            if (t.size() < 2) {
                failRuntime(rt, cmd + " requires a variable name");
                break;
            }
            if (isNumber(t[1])) {
                failRuntime(rt, cmd + " target cannot be a number");
                break;
            }
            int cur = getVarValue(rt, t[1]);
            cur += (cmd == "increment") ? 1 : -1;
            setVarValue(rt, t[1], cur);
            ++rt.lineIndex;
            continue;
        }

        if (cmd == "random") {
            if (t.size() < 4) {
                failRuntime(rt, "random requires destination, min, and max");
                break;
            }
            if (isNumber(t[1])) {
                failRuntime(rt, "random destination cannot be a number");
                break;
            }
            int minVal = evalSimpleNumber(rt, t[2]);
            int maxVal = evalSimpleNumber(rt, t[3]);
            if (maxVal < minVal) {
                swap(minVal, maxVal);
            }
            int span = maxVal - minVal + 1;
            int r = minVal + (span > 0 ? (rand() % span) : 0);
            setVarValue(rt, t[1], r);
            ++rt.lineIndex;
            continue;
        }

        if (cmd == "get_arr") {
            if (t.size() < 4) {
                failRuntime(rt, "get_arr requires destination, array, and index");
                break;
            }
            if (isNumber(t[1])) {
                failRuntime(rt, "get_arr destination cannot be a number");
                break;
            }
            string arrBase = resolveArrayBaseName(rt, t[2]);
            int idx = evalSimpleNumber(rt, t[3]);
            string key = arrBase + " " + to_string(idx);
            int val = rt.variables.count(key) ? rt.variables[key] : 0;
            setVarValue(rt, t[1], val);
            ++rt.lineIndex;
            continue;
        }

        if (cmd == "put_arr") {
            if (t.size() < 4) {
                failRuntime(rt, "put_arr requires array, index, and value");
                break;
            }
            string arrBase = resolveArrayBaseName(rt, t[1]);
            int idx = evalSimpleNumber(rt, t[2]);
            int val = evalSimpleNumber(rt, t[3]);
            rt.variables[arrBase + " " + to_string(idx)] = val;
            ++rt.lineIndex;
            continue;
        }

        if (cmd == "add_arr" || cmd == "subtract_arr" || cmd == "multiply_arr" || cmd == "divide_arr" || cmd == "modulo_arr") {
            if (t.size() < 4) {
                failRuntime(rt, cmd + " requires array, index, and operand");
                break;
            }
            string arrBase = resolveArrayBaseName(rt, t[1]);
            int idx = evalSimpleNumber(rt, t[2]);
            int rhs = evalSimpleNumber(rt, t[3]);
            string key = arrBase + " " + to_string(idx);
            int cur = rt.variables.count(key) ? rt.variables[key] : 0;
            if (cmd == "add_arr") cur += rhs;
            else if (cmd == "subtract_arr") cur -= rhs;
            else if (cmd == "multiply_arr") cur *= rhs;
            else if (cmd == "divide_arr") {
                if (rhs == 0) {
                    failRuntime(rt, "division by zero in " + cmd);
                    break;
                }
                cur /= rhs;
            } else if (cmd == "modulo_arr") {
                if (rhs == 0) {
                    failRuntime(rt, "modulo by zero in " + cmd);
                    break;
                }
                cur %= rhs;
            }
            rt.variables[key] = cur;
            ++rt.lineIndex;
            continue;
        }

        if (cmd == "increment_arr" || cmd == "decrement_arr") {
            if (t.size() < 3) {
                failRuntime(rt, cmd + " requires array and index");
                break;
            }
            string arrBase = resolveArrayBaseName(rt, t[1]);
            int idx = evalSimpleNumber(rt, t[2]);
            string key = arrBase + " " + to_string(idx);
            int cur = rt.variables.count(key) ? rt.variables[key] : 0;
            cur += (cmd == "increment_arr") ? 1 : -1;
            rt.variables[key] = cur;
            ++rt.lineIndex;
            continue;
        }

        if (cmd == "when") {
            bool cond = evalCondition(rt, t, 1);
            if (cond) {
                ++rt.lineIndex;
            } else {
                rt.lineIndex = findWhenBranchTarget(rt.lines, rt.lineIndex);
            }
            continue;
        }

        if (cmd == "otherwise") {
            rt.lineIndex = findMatchingBlockEnd(rt.lines, rt.lineIndex, "when", "end");
            continue;
        }

        if (cmd == "end") {
            ++rt.lineIndex;
            continue;
        }

        if (cmd == "while") {
            bool cond = evalCondition(rt, t, 1);
            if (cond) {
                ++rt.lineIndex;
            } else {
                rt.lineIndex = findLoopEnd(rt.lines, rt.lineIndex) + 1;
            }
            continue;
        }

        if (cmd == "repeat") {
            int whileLine = findMatchingWhileStart(rt.lines, rt.lineIndex);
            if (whileLine >= 0) {
                rt.lineIndex = whileLine;
            } else {
                ++rt.lineIndex;
            }
            continue;
        }

        if (cmd == "stop") {
            int loopEnd = findLoopEnd(rt.lines, rt.lineIndex);
            int depth = 1;
            int target = static_cast<int>(rt.lines.size());
            for (int i = rt.lineIndex + 1; i < static_cast<int>(rt.lines.size()); ++i) {
                vector<string> wt = splitWords(rt.lines[i]);
                if (wt.empty()) continue;
                string ww = toLower(wt[0]);
                if (ww == "while") ++depth;
                else if (ww == "repeat") {
                    --depth;
                    if (depth == 0) {
                        target = i + 1;
                        break;
                    }
                }
            }
            (void)loopEnd;
            rt.lineIndex = target;
            continue;
        }

        if (cmd == "skip") {
            int depth = 1;
            int target = static_cast<int>(rt.lines.size());
            for (int i = rt.lineIndex + 1; i < static_cast<int>(rt.lines.size()); ++i) {
                vector<string> wt = splitWords(rt.lines[i]);
                if (wt.empty()) continue;
                string ww = toLower(wt[0]);
                if (ww == "while") ++depth;
                else if (ww == "repeat") {
                    --depth;
                    if (depth == 0) {
                        target = i;
                        break;
                    }
                }
            }
            rt.lineIndex = target;
            continue;
        }

        if (cmd == "switch") {
            if (t.size() < 2) {
                failRuntime(rt, "switch requires a target value");
                break;
            }
            int targetVal = evalSimpleNumber(rt, t[1]);
            rt.switchStack.push_back(SwitchFrame{targetVal, false, false});
            ++rt.lineIndex;
            continue;
        }

        if (cmd == "match") {
            if (rt.switchStack.empty()) {
                failRuntime(rt, "match used outside switch");
                break;
            }
            SwitchFrame& frame = rt.switchStack.back();
            if (frame.inActiveBranch) {
                ++rt.lineIndex;
                continue;
            }
            int matchVal = (t.size() >= 2) ? evalSimpleNumber(rt, t[1]) : 0;
            if (!frame.matched && frame.targetValue == matchVal) {
                frame.matched = true;
                frame.inActiveBranch = true;
                ++rt.lineIndex;
            } else {
                ++rt.lineIndex;
                while (rt.lineIndex < static_cast<int>(rt.lines.size())) {
                    vector<string> nt = splitWords(rt.lines[rt.lineIndex]);
                    if (!nt.empty()) {
                        string nw = toLower(nt[0]);
                        if (nw == "match" || nw == "default" || nw == "conclude") {
                            break;
                        }
                    }
                    ++rt.lineIndex;
                }
            }
            continue;
        }

        if (cmd == "default") {
            if (rt.switchStack.empty()) {
                failRuntime(rt, "default used outside switch");
                break;
            }
            SwitchFrame& frame = rt.switchStack.back();
            if (!frame.matched) {
                frame.matched = true;
                frame.inActiveBranch = true;
                ++rt.lineIndex;
            } else {
                rt.lineIndex = findSwitchEnd(rt.lines, rt.lineIndex);
            }
            continue;
        }

        if (cmd == "break") {
            if (!rt.switchStack.empty()) {
                rt.switchStack.back().inActiveBranch = false;
            }
            rt.lineIndex = findSwitchEnd(rt.lines, rt.lineIndex);
            continue;
        }

        if (cmd == "conclude") {
            if (!rt.switchStack.empty()) {
                rt.switchStack.pop_back();
            }
            ++rt.lineIndex;
            continue;
        }

        if (cmd == "execute") {
            if (t.size() < 2) {
                failRuntime(rt, "execute requires a function name");
                break;
            }
            string fnName = t[1];
            int targetLine = findFunctionLine(rt, fnName);
            if (targetLine < 0) {
                failRuntime(rt, "unknown prism function '" + fnName + "'");
                break;
            }
            string callerFunc = rt.currentFunction;
            pushCallFrame(rt, callerFunc, "", rt.lineIndex + 1);
            bindCallArguments(rt, callerFunc, fnName, t, 2);
            rt.currentFunction = fnName;
            rt.lineIndex = targetLine + 1;
            continue;
        }

        if (cmd == "focus") {
            if (t.size() < 4) {
                failRuntime(rt, "focus syntax: focus <fn> [args...] into <dest>");
                break;
            }
            int intoPos = -1;
            for (int i = static_cast<int>(t.size()) - 1; i >= 2; --i) {
                if (toLower(t[i]) == "into") {
                    intoPos = i;
                    break;
                }
            }
            if (intoPos < 2 || intoPos + 1 >= static_cast<int>(t.size())) {
                failRuntime(rt, "focus requires 'into <destination>'");
                break;
            }
            string fnName = t[1];
            string destVar = t[intoPos + 1];
            if (isNumber(destVar)) {
                failRuntime(rt, "focus destination cannot be a number");
                break;
            }
            int targetLine = findFunctionLine(rt, fnName);
            if (targetLine < 0) {
                failRuntime(rt, "unknown prism function '" + fnName + "'");
                break;
            }
            string callerFunc = rt.currentFunction;
            string callerScopedDest = callerFunc + ":" + destVar;
            rt.unscopedVars.insert(callerScopedDest);

            vector<string> callTokens(t.begin(), t.begin() + intoPos);
            pushCallFrame(rt, callerFunc, callerScopedDest, rt.lineIndex + 1);
            bindCallArguments(rt, callerFunc, fnName, callTokens, 2);
            rt.currentFunction = fnName;
            rt.lineIndex = targetLine + 1;
            continue;
        }

        if (cmd == "return") {
            int retVal = (t.size() >= 2) ? evalSimpleNumber(rt, t[1]) : 0;
            string callerFunc;
            string retVar;
            int retLine;
            if (!popCallFrame(rt, callerFunc, retVar, retLine)) {
                closeColorIfOpen(rt);
                rt.execution = false;
                rt.finished = true;
                break;
            }
            rt.currentFunction = callerFunc;
            if (!retVar.empty()) {
                rt.variables[retVar] = retVal;
            }
            rt.lineIndex = retLine;
            continue;
        }

        if (cmd == "back") {
            string callerFunc;
            string retVar;
            int retLine;
            if (!popCallFrame(rt, callerFunc, retVar, retLine)) {
                closeColorIfOpen(rt);
                rt.execution = false;
                rt.finished = true;
                break;
            }
            rt.currentFunction = callerFunc;
            rt.lineIndex = retLine;
            continue;
        }

        ++rt.lineIndex;
    }

    if (rt.lineIndex >= static_cast<int>(rt.lines.size()) && !rt.waitingForInput) {
        closeColorIfOpen(rt);
        rt.execution = false;
        rt.finished = true;
    }
}

void registerIrisModuleFile(const string& filePath, const string& content) {
    string norm = filePath;
    replace(norm.begin(), norm.end(), '\\', '/');
    while (!norm.empty() && norm[0] == '/') {
        norm.erase(0, 1);
    }
    if (!norm.empty()) {
        g_rt.virtualModules[norm] = content;
    }
}

void clearIrisModuleFiles() {
    g_rt.virtualModules.clear();
}

void loadIrisTextArray(const string& arrName, const string& data) {
    string cleanName = trim(arrName);
    if (cleanName.empty()) return;
    g_rt.unscopedVars.insert(cleanName);
    size_t i = 0;
    for (; i < data.size(); ++i) {
        int code = static_cast<int>(static_cast<unsigned char>(data[i]));
        g_rt.variables[cleanName + " " + to_string(i)] = code;
    }
    g_rt.variables[cleanName + " " + to_string(i)] = 0;
}

void initIris(const string& sourceCode) {
    srand(static_cast<unsigned int>(time(nullptr)));
    map<string, string> savedModules = g_rt.virtualModules;
    g_rt.reset();
    g_rt.virtualModules = savedModules;
    g_rt.finished = false;
    set<string> visited;
    string expanded = expandImportsInSource(sourceCode, g_rt.virtualModules, visited);
    g_rt.lines = parseLinesFromString(expanded);
    indexFunctions(g_rt);
    g_rt.lineIndex = 0;
}

void runIris() {
    if (g_rt.finished && g_rt.lines.empty()) return;
    runLoopUntilPauseOrEnd(g_rt);
}

void startIris(const string& sourceCode) {
    initIris(sourceCode);
    runIris();
}

void submitIrisInput(int value) {
    if (!g_rt.waitingForInput) return;

    if (g_rt.inputMode == InputMode::IntVar) {
        setVarValue(g_rt, g_rt.pendingVarName, value);
    } else if (g_rt.inputMode == InputMode::IntArray) {
        string key = g_rt.pendingVarName + " " + to_string(g_rt.pendingArrIndex);
        g_rt.variables[key] = value;
    } else if (g_rt.inputMode == InputMode::SingleChar) {
        setVarValue(g_rt, g_rt.pendingVarName, value);
    } else if (g_rt.inputMode == InputMode::CharArray) {
        string key = g_rt.pendingVarName + " " + to_string(g_rt.pendingArrIndex);
        g_rt.variables[key] = value;
    }

    g_rt.waitingForInput = false;
    g_rt.inputMode = InputMode::None;
    g_rt.pendingVarName.clear();
    g_rt.pendingArrIndex = 0;

    runLoopUntilPauseOrEnd(g_rt);
}

void submitIrisTextInput(const string& rawText) {
    if (!g_rt.waitingForInput) return;

    if (g_rt.inputMode == InputMode::SingleChar) {
        int code = rawText.empty() ? 0 : static_cast<int>(static_cast<unsigned char>(rawText[0]));
        setVarValue(g_rt, g_rt.pendingVarName, code);
    } else if (g_rt.inputMode == InputMode::CharArray) {
        size_t i = 0;
        for (; i < rawText.size(); ++i) {
            int code = static_cast<int>(static_cast<unsigned char>(rawText[i]));
            g_rt.variables[g_rt.pendingVarName + " " + to_string(i)] = code;
        }
        g_rt.variables[g_rt.pendingVarName + " " + to_string(i)] = 0;
    } else if (g_rt.inputMode == InputMode::IntVar) {
        string t = trim(rawText);
        int val = isNumber(t) ? stoi(t) : 0;
        setVarValue(g_rt, g_rt.pendingVarName, val);
    } else if (g_rt.inputMode == InputMode::IntArray) {
        string t = trim(rawText);
        int val = isNumber(t) ? stoi(t) : 0;
        string key = g_rt.pendingVarName + " " + to_string(g_rt.pendingArrIndex);
        g_rt.variables[key] = val;
    }

    g_rt.waitingForInput = false;
    g_rt.inputMode = InputMode::None;
    g_rt.pendingVarName.clear();
    g_rt.pendingArrIndex = 0;

    runLoopUntilPauseOrEnd(g_rt);
}

void appendIrisInputEcho(const string& text) {
    appendEscaped(g_rt.output, text);
    g_rt.output << "\n";
}

string getIrisOutput() {
    return g_rt.output.str();
}

string getIrisCurrentColor() {
    return g_rt.currentColorHex;
}

bool isIrisWaiting() {
    return g_rt.waitingForInput;
}

bool isIrisFinished() {
    return g_rt.finished;
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_BINDINGS(iris_module) {
    emscripten::function("registerIrisModuleFile", &registerIrisModuleFile);
    emscripten::function("clearIrisModuleFiles", &clearIrisModuleFiles);
    emscripten::function("loadIrisTextArray", &loadIrisTextArray);
    emscripten::function("initIris", &initIris);
    emscripten::function("runIris", &runIris);
    emscripten::function("startIris", &startIris);
    emscripten::function("submitIrisInput", &submitIrisInput);
    emscripten::function("submitIrisTextInput", &submitIrisTextInput);
    emscripten::function("appendIrisInputEcho", &appendIrisInputEcho);
    emscripten::function("getIrisOutput", &getIrisOutput);
    emscripten::function("getIrisCurrentColor", &getIrisCurrentColor);
    emscripten::function("isIrisWaiting", &isIrisWaiting);
    emscripten::function("isIrisFinished", &isIrisFinished);
}
#endif
