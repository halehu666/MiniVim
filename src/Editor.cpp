#include "Editor.hpp"

#include <algorithm>
#include <cctype>
#include <exception>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TextLayout.hpp"

namespace sjtu {

namespace {

//去掉字符串两端的空格和 Tab. 全部是空白时返回空字符串.
std::string Trim(std::string value) {
    const std::size_t first = value.find_first_not_of(" \t");
    if (first == std::string::npos) {
        return {};
    }

    const std::size_t last = value.find_last_not_of(" \t");
    return value.substr(first, last - first + 1);
}

//判断是否为ASCII可打印字符,Tab由插入模式另外处理
bool IsPrintable(char value) { return value >= 0x20U && value < 0x7FU; }

//判断 input 是不是 full 的非空前缀.
//用于实现 :w/:write、:q/:quit、:e/:edit 的缩写:
//w, wr, wri, writ, write 都匹配 write.
bool IsCommandPrefix(const std::string& input, const std::string& full) {
    return !input.empty() &&
           full.size() >= input.size() &&
           full.compare(0, input.size(), input) == 0;
}

// ===== 操作符(d/c/y)和粘贴共用的文本范围工具 =====

bool IsBlankChar(char value) {
    return value == ' ' || value == '\t';
}

bool IsBlankText(std::string_view text) {
    for (char value : text) {
        if (!IsBlankChar(value)) {
            return false;
        }
    }
    return true;
}

//行内第一个非空白字符; 整行都是空白时返回最后一个字符.
std::size_t FirstNonBlankColumn(const std::string& line) {
    if (line.empty()) {
        return 0;
    }
    std::size_t column = 0;
    while (column < line.size() && IsBlankChar(line[column])) {
        ++column;
    }
    return column == line.size() ? line.size() - 1 : column;
}

//一次操作的范围. start 是文本顺序中较早的位置, end 是较晚的位置.
struct TextRange {
    Position start;
    Position end;
    bool linewise{false};
    bool inclusive{false};
    //只有 Visual 选中的行尾新行单元才允许把 newline 算进范围.
    bool end_newline_allowed{false};
};

//字符级范围右端点的"后一个位置"(用于 substr 和删除).
std::size_t RangeEndColumn(const Buffer& buffer, const TextRange& range) {
    const std::string& line = buffer.GetLineAt(range.end.row_);
    std::size_t column = range.end.column_;
    if (range.inclusive && !line.empty()) {
        ++column;
    }
    return std::min(column, line.size());
}

//Visual 模式下光标允许停在“行尾之后的新行单元”(column == line.size()).
//只有该行后面真的还有下一行时，这个单元才代表一个真实的换行符。
bool RangeIncludesEndNewline(const Buffer& buffer, const TextRange& range) {
    if (range.linewise || !range.inclusive ||
        !range.end_newline_allowed) {
        return false;
    }
    if (range.end.row_ + 1 >= buffer.GetLineCount()) {
        return false;
    }
    const std::string& line = buffer.GetLineAt(range.end.row_);
    return range.end.column_ >= line.size();
}

//字符级范围是否为空. 空范围执行 d/y 无效果, 执行 c 会直接进入 Insert.
bool RangeIsEmpty(const Buffer& buffer, const TextRange& range) {
    if (range.linewise) {
        return false;
    }
    if (range.start.row_ != range.end.row_) {
        return false;
    }
    const std::string& line = buffer.GetLineAt(range.start.row_);
    const bool end_newline = RangeIncludesEndNewline(buffer, range);
    if (line.empty()) {
        return !end_newline;
    }
    if (range.start.column_ >= line.size()) {
        return !end_newline;
    }
    if (!range.inclusive) {
        return range.start.column_ >= RangeEndColumn(buffer, range);
    }
    return range.start.column_ > range.end.column_;
}

//提取范围的文本. 行级范围用 '\n' 分隔各行; 字符级范围保留跨行时的换行.
std::string ExtractRangeText(const Buffer& buffer, const TextRange& range) {
    if (range.linewise) {
        std::string text;
        for (std::size_t row = range.start.row_; row <= range.end.row_; ++row) {
            if (row != range.start.row_) {
                text.push_back('\n');
            }
            text += buffer.GetLineAt(row);
        }
        return text;
    }

    if (RangeIsEmpty(buffer, range)) {
        return {};
    }

    const bool end_newline = RangeIncludesEndNewline(buffer, range);
    std::string text;
    for (std::size_t row = range.start.row_; row <= range.end.row_; ++row) {
        const std::string& line = buffer.GetLineAt(row);
        const std::size_t from =
            row == range.start.row_
                ? std::min(range.start.column_, line.size())
                : 0;
        std::size_t to;
        bool newline_after = false;
        if (row == range.end.row_) {
            if (end_newline) {
                to = line.size();
                newline_after = true;
            } else {
                to = RangeEndColumn(buffer, range);
            }
        } else {
            to = line.size();
            newline_after = true;
        }
        if (from < to) {
            text += line.substr(from, to - from);
        }
        if (newline_after) {
            text.push_back('\n');
        }
    }
    return text;
}

//删除字符级范围. 跨行时把首尾两行拼起来并删掉中间行.
void DeleteCharRange(Buffer& buffer, const TextRange& range) {
    if (range.linewise || RangeIsEmpty(buffer, range)) {
        return;
    }

    const bool end_newline = RangeIncludesEndNewline(buffer, range);
    const std::size_t start_row = range.start.row_;
    std::size_t end_row = range.end.row_;
    std::size_t end_column = 0;
    if (end_newline) {
        end_row = range.end.row_ + 1;
        end_column = 0;
    } else {
        end_column = RangeEndColumn(buffer, range);
    }

    if (start_row == end_row) {
        std::string line = buffer.GetLineAt(start_row);
        const std::size_t from =
            std::min(range.start.column_, line.size());
        const std::size_t to = std::min(end_column, line.size());
        line = line.substr(0, from) + line.substr(to);
        buffer.SetLine(start_row, std::move(line));
        return;
    }

    const std::string& start_line = buffer.GetLineAt(start_row);
    const std::string& end_line = buffer.GetLineAt(end_row);
    std::string merged =
        start_line.substr(0, std::min(range.start.column_,
                                      start_line.size())) +
        end_line.substr(std::min(end_column, end_line.size()));
    buffer.SetLine(start_row, std::move(merged));

    for (std::size_t row = end_row + 1; row > start_row + 1; --row) {
        buffer.EraseLine(row - 1);
    }
}

//删除整行范围, 并返回删除后光标应该所在的位置.
Position DeleteLineRange(Buffer& buffer, std::size_t first, std::size_t last) {
    for (std::size_t row = last + 1; row > first; --row) {
        buffer.EraseLine(row - 1);
    }

    const std::size_t row = std::min(first, buffer.GetLineCount() - 1);
    return {row, FirstNonBlankColumn(buffer.GetLineAt(row))};
}

//把整行范围替换成一个空行, 供 cc/c{motion} 进入 Insert 使用.
Position ChangeLineRange(Buffer& buffer, std::size_t first, std::size_t last) {
    buffer.SetLine(first, "");
    for (std::size_t row = last; row > first; --row) {
        buffer.EraseLine(row);
    }
    return {first, 0};
}

//d 的课程特例: 字符级范围跨行时, 如果起点前只有空白、终点后没有非空白,
//整条删除会退化成行级删除.
bool ShouldAutoLinewise(const Buffer& buffer, const TextRange& range) {
    if (range.linewise || range.start.row_ == range.end.row_) {
        return false;
    }

    const std::string& start_line = buffer.GetLineAt(range.start.row_);
    if (!IsBlankText(std::string_view(start_line).substr(0, range.start.column_))) {
        return false;
    }

    const std::string& end_line = buffer.GetLineAt(range.end.row_);
    const std::size_t end_column = RangeEndColumn(buffer, range);
    return IsBlankText(std::string_view(end_line).substr(
        std::min(end_column, end_line.size())));
}

// >{motion} / <{motion} / >> / << 的缩进实现.
// 右移: 前导空白替换成 W + 4 个空格.
// 左移: 前导空白替换成 max(0, W - 4) 个空格.
void ApplyIndentRange(Buffer& buffer, Window& window, const TextRange& range,
                      bool right) {
    if (!range.linewise && RangeIsEmpty(buffer, range)) {
        return;
    }

    std::size_t first_row = range.start.row_;
    std::size_t last_row = range.end.row_;

    // Exclusive 字符级范围终点在较后行的第 0 列时, 终点行不包含在范围内.
    if (!range.linewise && first_row < last_row &&
        !range.inclusive && range.end.column_ == 0) {
        --last_row;
    }

    for (std::size_t row = first_row; row <= last_row; ++row) {
        const std::string old_line = buffer.GetLineAt(row);

        // 真正的空行保持为空.
        if (old_line.empty()) {
            continue;
        }

        std::size_t prefix_end = 0;
        std::size_t width = 0;
        while (prefix_end < old_line.size() &&
               (old_line[prefix_end] == ' ' || old_line[prefix_end] == '\t')) {
            width = NextScreenColumn(width, old_line[prefix_end]);
            ++prefix_end;
        }

        const std::size_t new_width =
            right ? width + 4 : (width > 4 ? width - 4 : 0);

        std::string new_line(new_width, ' ');
        new_line += old_line.substr(prefix_end);

        if (new_line != old_line) {
            buffer.SetLine(row, std::move(new_line));
        }
    }

    // 即使没有实际修改文本, 也要把光标放到第一条受影响行的 ^ 位置.
    const std::string& first_line = buffer.GetLineAt(first_row);
    const std::size_t column = FirstNonBlankColumn(first_line);
    window.SetCursor(buffer, {first_row, column}, false);
}

bool IsTextObjectWordChar(char value) {
    return std::isalnum(static_cast<unsigned char>(value)) || value == '_';
}

bool IsTextObjectSpace(char value) {
    return value == ' ' || value == '\t';
}

//计算 operator + text object 的 range. 只做常用对象的简化实现.
std::optional<TextRange> FindTextObjectRange(const Buffer& buffer,
                                             Position origin, char object,
                                             bool inner, std::size_t count) {
    (void)count;
    if (origin.row_ >= buffer.GetLineCount()) {
        return std::nullopt;
    }
    const std::string& line = buffer.GetLineAt(origin.row_);

    //段落对象是整行范围的.
    if (object == 'p') {
        std::size_t first = origin.row_;
        std::size_t last = origin.row_;
        if (line.empty()) {
            if (!inner) {
                while (last + 1 < buffer.GetLineCount() &&
                       buffer.GetLineAt(last + 1).empty()) {
                    ++last;
                }
            }
            TextRange range;
            range.start = {first, 0};
            range.end = {last, 0};
            range.linewise = true;
            return range;
        }
        while (first > 0 && !buffer.GetLineAt(first - 1).empty()) {
            --first;
        }
        while (last + 1 < buffer.GetLineCount() &&
               !buffer.GetLineAt(last + 1).empty()) {
            ++last;
        }
        if (!inner) {
            while (last + 1 < buffer.GetLineCount() &&
                   buffer.GetLineAt(last + 1).empty()) {
                ++last;
            }
        }
        TextRange range;
        range.start = {first, 0};
        range.end = {last, 0};
        range.linewise = true;
        return range;
    }

    if (line.empty()) {
        return std::nullopt;
    }
    if (origin.column_ >= line.size()) {
        origin.column_ = line.size() - 1;
    }

    if (object == 'w' || object == 'W') {
        const bool big_word = object == 'W';
        auto word_class = [big_word](char value) {
            if (IsTextObjectSpace(value)) {
                return 1;
            }
            if (big_word) {
                return 2;
            }
            return IsTextObjectWordChar(value) ? 2 : 0;
        };

        const std::size_t column = origin.column_;

        if (count > 1) {
            //count 个 inner/outer word: 连续扩展 count 个同类/异类字符块.
            std::size_t start = column;
            std::size_t end = column;
            const int cls = word_class(line[column]);
            while (start > 0 && word_class(line[start - 1]) == cls) {
                --start;
            }
            while (end + 1 < line.size() &&
                   word_class(line[end + 1]) == cls) {
                ++end;
            }
            std::size_t runs = 1;
            while (runs < count && end + 1 < line.size()) {
                const int next_cls = word_class(line[end + 1]);
                ++end;
                while (end + 1 < line.size() &&
                       word_class(line[end + 1]) == next_cls) {
                    ++end;
                }
                ++runs;
            }
            if (!inner) {
                if (end + 1 < line.size() &&
                    word_class(line[end + 1]) == 1) {
                    while (end + 1 < line.size() &&
                           word_class(line[end + 1]) == 1) {
                        ++end;
                    }
                } else {
                    while (start > 0 &&
                           word_class(line[start - 1]) == 1) {
                        --start;
                    }
                }
            }
            TextRange range;
            range.start = {origin.row_, start};
            range.end = {origin.row_, end};
            range.inclusive = true;
            return range;
        }

        const int current_class = word_class(line[column]);
        std::size_t start = column;
        std::size_t end = column;

        if (current_class == 1) {
            while (start > 0 && word_class(line[start - 1]) == 1) {
                --start;
            }
            while (end + 1 < line.size() && word_class(line[end + 1]) == 1) {
                ++end;
            }
            if (!inner) {
                std::size_t next = end + 1;
                if (next < line.size()) {
                    const int cls = word_class(line[next]);
                    while (next < line.size() && word_class(line[next]) == cls) {
                        end = next;
                        ++next;
                    }
                }
            }
        } else {
            while (start > 0 &&
                   word_class(line[start - 1]) == current_class) {
                --start;
            }
            while (end + 1 < line.size() &&
                   word_class(line[end + 1]) == current_class) {
                ++end;
            }
            if (!inner) {
                if (end + 1 < line.size() &&
                    word_class(line[end + 1]) == 1) {
                    while (end + 1 < line.size() &&
                           word_class(line[end + 1]) == 1) {
                        ++end;
                    }
                } else {
                    while (start > 0 && word_class(line[start - 1]) == 1) {
                        --start;
                    }
                }
            }
        }

        TextRange range;
        range.start = {origin.row_, start};
        range.end = {origin.row_, end};
        range.inclusive = true;
        return range;
    }

    if (object == 's') {
        std::size_t start = 0;
        for (std::size_t i = origin.column_; i > 0; --i) {
            const char value = line[i - 1];
            if (value == '.' || value == '!' || value == '?') {
                start = i;
                break;
            }
        }
        while (start < line.size() && IsTextObjectSpace(line[start])) {
            ++start;
        }
        std::size_t end = line.size();
        for (std::size_t i = origin.column_; i < line.size(); ++i) {
            const char value = line[i];
            if (value == '.' || value == '!' || value == '?') {
                end = i;
                break;
            }
        }
        if (!inner) {
            while (end + 1 < line.size() &&
                   IsTextObjectSpace(line[end + 1])) {
                ++end;
            }
        }
        if (start > end) {
            return std::nullopt;
        }
        TextRange range;
        range.start = {origin.row_, start};
        range.end = {origin.row_, end};
        range.inclusive = true;
        return range;
    }

    char open = 0;
    char close = 0;
    switch (object) {
    case '(':
    case ')':
    case 'b':
        open = '(';
        close = ')';
        break;
    case '[':
    case ']':
        open = '[';
        close = ']';
        break;
    case '{':
    case '}':
    case 'B':
        open = '{';
        close = '}';
        break;
    case '<':
    case '>':
        open = '<';
        close = '>';
        break;
    default:
        break;
    }

    if (open != 0) {
        struct BracketPair {
            Position open;
            Position close;
        };
        std::vector<BracketPair> stack;
        std::vector<BracketPair> pairs;
        for (std::size_t row = 0; row < buffer.GetLineCount(); ++row) {
            const std::string& current = buffer.GetLineAt(row);
            for (std::size_t column = 0; column < current.size(); ++column) {
                if (current[column] == open) {
                    stack.push_back({{row, column}, {0, 0}});
                } else if (current[column] == close && !stack.empty()) {
                    BracketPair pair = stack.back();
                    stack.pop_back();
                    pair.close = {row, column};
                    pairs.push_back(pair);
                }
            }
        }

        auto less_equal_pos = [](const Position& a, const Position& b) {
            return a.row_ < b.row_ ||
                   (a.row_ == b.row_ && a.column_ <= b.column_);
        };

        std::vector<BracketPair> enclosing;
        for (const BracketPair& pair : pairs) {
            if (less_equal_pos(pair.open, origin) &&
                less_equal_pos(origin, pair.close)) {
                enclosing.push_back(pair);
            }
        }
        if (enclosing.empty()) {
            return std::nullopt;
        }

        //从最内层向外排列; count 就是向外取第 count 层.
        std::sort(enclosing.begin(), enclosing.end(),
                  [](const BracketPair& a, const BracketPair& b) {
                      if (a.open.row_ != b.open.row_) {
                          return a.open.row_ > b.open.row_;
                      }
                      return a.open.column_ > b.open.column_;
                  });
        std::size_t index = count > 0 ? count - 1 : 0;
        if (index >= enclosing.size()) {
            index = enclosing.size() - 1;
        }
        const BracketPair& chosen = enclosing[index];

        TextRange range;
        range.inclusive = true;
        if (!inner) {
            range.start = chosen.open;
            range.end = chosen.close;
        } else if (chosen.open.row_ == chosen.close.row_) {
            if (chosen.open.column_ + 1 >= chosen.close.column_) {
                return std::nullopt;
            }
            range.start = {chosen.open.row_, chosen.open.column_ + 1};
            range.end = {chosen.close.row_, chosen.close.column_ - 1};
        } else {
            range.start = {chosen.open.row_, chosen.open.column_ + 1};
            if (chosen.close.column_ == 0) {
                const std::size_t previous = chosen.close.row_ - 1;
                range.end = {previous, buffer.GetLineAt(previous).size()};
                range.end_newline_allowed = true;
            } else {
                range.end = {chosen.close.row_, chosen.close.column_ - 1};
            }
        }
        return range;
    }

    if (object == '"' || object == '\'' || object == '`') {
        std::vector<std::size_t> positions;
        for (std::size_t i = 0; i < line.size(); ++i) {
            if (line[i] == object) {
                positions.push_back(i);
            }
        }
        bool found = false;
        std::size_t left = 0;
        std::size_t right = 0;
        for (std::size_t i = 0; i + 1 < positions.size(); i += 2) {
            if (origin.column_ >= positions[i] &&
                origin.column_ <= positions[i + 1]) {
                left = positions[i];
                right = positions[i + 1];
                found = true;
                break;
            }
        }
        if (!found) {
            for (std::size_t i = 0; i + 1 < positions.size(); i += 2) {
                if (positions[i] > origin.column_) {
                    left = positions[i];
                    right = positions[i + 1];
                    found = true;
                    break;
                }
            }
        }
        if (!found) {
            return std::nullopt;
        }
        if (inner && left + 1 >= right) {
            return std::nullopt;
        }
        TextRange range;
        range.start = {origin.row_, inner ? left + 1 : left};
        range.end = {origin.row_, inner ? right - 1 : right};
        range.inclusive = true;
        return range;
    }

    return std::nullopt;
}

//把字符串按 '\n' 切成多行, 保留空字符串行.
std::vector<std::string> SplitLines(const std::string& text) {
    std::vector<std::string> lines(1);
    for (char value : text) {
        if (value == '\n') {
            lines.emplace_back();
        } else {
            lines.back().push_back(value);
        }
    }
    return lines;
}

//把一个按键编码成宏寄存器里的字符.
//Esc -> 0x1b, Enter -> '\n', Backspace -> '\b', Delete -> 0x7f.
void AppendMacroKey(std::string& text, KeyEvent key) {
    switch (key.code_) {
    case KeyCode::Character:
        text.push_back(key.value_);
        break;
    case KeyCode::Escape:
        text.push_back('\x1b');
        break;
    case KeyCode::Enter:
        text.push_back('\n');
        break;
    case KeyCode::Backspace:
        text.push_back('\b');
        break;
    case KeyCode::Delete:
        text.push_back('\x7f');
        break;
    default:
        break;
    }
}

//判断 action 是否是指入 Insert 的命令(i/I/a/A/o/O).
bool IsInsertCommandAction(ActionKind kind) {
    switch (kind) {
    case ActionKind::InsertBefore:
    case ActionKind::InsertAfter:
    case ActionKind::InsertAtFirstNonBlank:
    case ActionKind::InsertAtLineEnd:
    case ActionKind::OpenLineBelow:
    case ActionKind::OpenLineAbove:
        return true;
    default:
        return false;
    }
}

//判断 action 是否是可以用 . 重复的普通修改命令.
bool IsRepeatableModification(ActionKind kind) {
    switch (kind) {
    case ActionKind::Delete:
    case ActionKind::DeleteLine:
    case ActionKind::DeleteChar:
    case ActionKind::DeleteCharBefore:
    case ActionKind::ReplaceChar:
    case ActionKind::JoinLines:
    case ActionKind::ToggleCase:
    case ActionKind::PutAfter:
    case ActionKind::PutBefore:
    case ActionKind::IndentLeft:
    case ActionKind::IndentRight:
    case ActionKind::IndentLeftLine:
    case ActionKind::IndentRightLine:
        return true;
    default:
        return false;
    }
}

//i/I/a/A/o/O 对应的插入命令字符.
char InsertCommandForAction(ActionKind kind) {
    switch (kind) {
    case ActionKind::InsertBefore: return 'i';
    case ActionKind::InsertAfter: return 'a';
    case ActionKind::InsertAtFirstNonBlank: return 'I';
    case ActionKind::InsertAtLineEnd: return 'A';
    case ActionKind::OpenLineBelow: return 'o';
    case ActionKind::OpenLineAbove: return 'O';
    default: return 0;
    }
}

//把寄存器里的宏文本解码回按键序列.
std::vector<KeyEvent> DecodeMacroKeys(const std::string& text) {
    std::vector<KeyEvent> keys;
    for (char value : text) {
        switch (value) {
        case '\x1b':
            keys.push_back(KeyEvent{KeyCode::Escape, 0});
            break;
        case '\n':
        case '\r':
            keys.push_back(KeyEvent{KeyCode::Enter, 0});
            break;
        case '\b':
            keys.push_back(KeyEvent{KeyCode::Backspace, 0});
            break;
        case '\x7f':
            keys.push_back(KeyEvent{KeyCode::Delete, 0});
            break;
        default:
            keys.push_back(KeyEvent::Character(value));
            break;
        }
    }
    return keys;
}

} // namespace

//用path初始化文件缓冲区,Terminal构造时会准备好终端输入环境
Editor::Editor(const std::filesystem::path& path) : buffer_(path), terminal_() {}

void Editor::Run() {
    //每轮先刷新画面,再读取并处理一个按键;退出循环后清屏
    while (running_) {
        RefreshScreen();
        ProcessKey(terminal_.ReadKey());
    }
    terminal_.ClearScreen();
}

//返回编辑器是否还需要继续运行
bool Editor::IsRunning() const noexcept {
    //Basic 框架中的实现固定返回 false; 这里修正为真实状态,
    //避免以后有代码使用它时得到错误结果.
    return running_;
}

void Editor::RefreshScreen() {
    //1. 获取终端大小(GetScreenSize),更新窗口可显示的范围,并让光标落在可见区域内
    //2. 把当前模式、命令和提示打包成RenderState
    //3. 让Renderer生成一帧字符串,再交给Terminal输出
    //这里是你唯一需要调用Terminal中的接口的地方,请调用WriteOutput
    ScreenSize sz = terminal_.GetScreenSize();
    window_.Resize(sz);
    window_.EnsureCursorVisible(buffer_);

    RenderState st;
    st.mode_ = mode_;
    st.command_ = command_;
    st.command_prefix_ = mode_ == Mode::Search ? (search_backward_ ? "?" : "/") : ":";
    st.message_ = message_;
    st.number_ = number_;
    st.relativenumber_ = relativenumber_;
    st.visual_ = mode_ == Mode::Visual;
    st.visual_linewise_ = visual_linewise_;
    st.visual_anchor_ = visual_anchor_;

    std::string frame = renderer_.Render(buffer_, window_, st);
    terminal_.WriteOutput(frame);
}

void Editor::ProcessKey(KeyEvent key) {
    //1. (可选)先处理所有模式都能使用的Ctrl-Q,用于紧急退出
    //2. 按当前模式分发给命令行或插入模式的处理函数
    //3. Normal模式下清除旧提示,将按键交给parser,再执行生成的Action
    if (key.IsControl('Q')) {
        running_ = false;
        return;
    }

    //宏录制期间记录每一个按键; Normal 命令起点的 q 用来结束录制.
    if (recording_ && !replaying_macro_) {
        if (mode_ == Mode::Normal && key.code_ == KeyCode::Character &&
            key.value_ == 'q' && normal_parser_.IsIdle()) {
            StopMacro();
            return;
        }
        RecordMacroKey(key);
    }

    //每次进入 Normal 命令起点时, 结算上一条修改并开始新的 undo 快照.
    if (mode_ == Mode::Normal && normal_parser_.IsIdle()) {
        if (have_pending_snapshot_) {
            Snapshot current = CaptureSnapshot();
            if (current.lines != pending_snapshot_.lines) {
                UpdateLineUndo(pending_snapshot_, current);
                undo_stack_.push_back(pending_snapshot_);
                redo_stack_.clear();
            }
            pending_snapshot_ = std::move(current);
        } else {
            pending_snapshot_ = CaptureSnapshot();
            have_pending_snapshot_ = true;
        }
    }

    if (mode_ == Mode::Search) {
        HandleSearch(key);
        return;
    }
    if (mode_ == Mode::CommandLine) {
        HandleCommandLine(key);
        return;
    }
    if (mode_ == Mode::Insert) {
        HandleInsert(key);
        return;
    }
    if (mode_ == Mode::Visual) {
        HandleVisual(key);
        return;
    }

    //Normal 模式下,每次按键都清除上一次的提示信息.
    //例如上次 :q 失败提示"有修改",按下一个键后提示消失.
    message_.clear();
    Execute(normal_parser_.Feed(key));
}

void Editor::Execute(const EditorAction& action) {
    //记录最近一次修改, 供 . 使用. . 自己不再覆盖该记录.
    if (action.kind_ != ActionKind::Repeat) {
        SaveRepeatState(action);
    }

    //根据Action的种类调用对应模块
    switch (action.kind_) {
    case ActionKind::None:
        //命令尚未输完(例如刚按了数字或 g 前缀),继续等待.
        return;

    case ActionKind::Move:
        //交给Window执行移动. count 和 has_count 一起传过去.
        window_.ApplyMotion(buffer_, action.motion_.value(),
                            action.count_, action.has_count_);
        return;

    case ActionKind::InsertBefore:
        //i: 在当前字符之前进入 Insert.
        EnterInsert(window_.GetCursor(), 'i', action.count_);
        return;

    case ActionKind::InsertAfter: {
        //a: 在当前字符之后进入 Insert.
        Position pos = window_.GetCursor();
        std::string line = buffer_.GetLineAt(pos.row_);
        if (!line.empty() && pos.column_ < line.size()) {
            ++pos.column_;
        }
        EnterInsert(pos, 'a', action.count_);
        return;
    }

    case ActionKind::InsertAtFirstNonBlank: {
        //I: 在当前行第一个非空白字符之前进入 Insert.
        //整行只有空格/Tab 时从第 0 列开始; 真正的空行也在 0 列.
        Position pos = window_.GetCursor();
        const std::string& line = buffer_.GetLineAt(pos.row_);
        std::size_t column = 0;
        while (column < line.size() &&
               (line[column] == ' ' || line[column] == '\t')) {
            ++column;
        }
        pos.column_ = column == line.size() ? 0 : column;
        EnterInsert(pos, 'I', action.count_);
        return;
    }

    case ActionKind::InsertAtLineEnd: {
        //A: 在当前行行末进入 Insert.
        Position pos = window_.GetCursor();
        pos.column_ = buffer_.GetLineAt(pos.row_).size();
        EnterInsert(pos, 'A', action.count_);
        return;
    }

    case ActionKind::OpenLineBelow: {
        //o: 在当前行下面新建空行, 并在新行进入 Insert.
        Position pos = window_.GetCursor();
        buffer_.InsertLine(pos.row_ + 1, "");
        EnterInsert({pos.row_ + 1, 0}, 'o', action.count_);
        return;
    }

    case ActionKind::OpenLineAbove: {
        //O: 在当前行上面新建空行, 并在新行进入 Insert.
        Position pos = window_.GetCursor();
        buffer_.InsertLine(pos.row_, "");
        EnterInsert({pos.row_, 0}, 'O', action.count_);
        return;
    }

    case ActionKind::EnterCommandLine:
        //进入Command Mode
        //记得清空当前的message之类的遗留状态
        message_.clear();
        command_.clear();
        mode_ = Mode::CommandLine;
        return;

    // ===== 本批新增的简单编辑动作 =====
    case ActionKind::JoinLines:
        JoinLines(action.count_);
        return;

    case ActionKind::ReplaceChar:
        //character_ 只在 parser 完整收到 r 后的字符时才存在.
        if (action.character_.has_value()) {
            ReplaceCharacter(action.character_.value(), action.count_);
        }
        return;

    case ActionKind::DeleteChar:
        DeleteCharacter(action.count_, action.register_);
        return;

    case ActionKind::DeleteCharBefore:
        DeleteCharacterBefore(action.count_, action.register_);
        return;

    case ActionKind::ToggleCase:
        ToggleCase(action.count_);
        return;

    case ActionKind::Repeat:
        RepeatLastChange(action.count_, action.has_count_);
        return;

    case ActionKind::Undo:
        PerformUndo();
        return;

    case ActionKind::UndoLine:
        PerformLineUndo();
        return;

    case ActionKind::Redo:
        PerformRedo();
        return;

    case ActionKind::VisualChar:
        EnterVisual(false, action.count_, action.has_count_);
        return;

    case ActionKind::VisualLine:
        EnterVisual(true, action.count_, action.has_count_);
        return;

    // ===== 本批新增的窗口滚动动作 =====
    case ActionKind::ScrollTop:
        window_.ScrollTop();
        return;

    case ActionKind::ScrollCenter:
        window_.ScrollCenter();
        return;

    case ActionKind::ScrollBottom:
        window_.ScrollBottom();
        return;

    case ActionKind::ScrollViewDown:
        // action.count_ 已经由 NormalModeParser 解析并携带进来.
        window_.ScrollViewDown(buffer_, action.count_);
        return;

    case ActionKind::ScrollViewUp:
        window_.ScrollViewUp(buffer_, action.count_);
        return;

    case ActionKind::HalfPageDown:
    case ActionKind::HalfPageUp: {
        const std::size_t height =
            std::max<std::size_t>(window_.GetViewport().rows_, 1);
        const std::size_t step =
            action.has_count_ ? action.count_
                              : std::max<std::size_t>(1, height / 2);
        window_.HalfPage(buffer_, step, action.kind_ == ActionKind::HalfPageDown);
        return;
    }

    // ===== d/c/y 操作符 =====
    case ActionKind::Delete:
    case ActionKind::Change:
    case ActionKind::Yank:
        if (action.motion_ == Motion::TextObject) {
            ExecuteTextObjectOperator(
                action.kind_, action.character_.value(),
                action.text_object_inner_, action.count_, action.register_);
            return;
        }
        ExecuteOperator(action.kind_, action.motion_.value(),
                        action.count_, action.has_count_, action.register_);
        return;

    case ActionKind::DeleteLine:
    case ActionKind::ChangeLine:
    case ActionKind::YankLine:
        ExecuteLineOperator(action.kind_, action.count_, action.register_);
        return;

    // ===== 缩进 operator =====
    case ActionKind::IndentLeft:
    case ActionKind::IndentRight:
        ExecuteOperator(action.kind_, action.motion_.value(),
                        action.count_, action.has_count_, action.register_);
        return;

    case ActionKind::IndentLeftLine:
    case ActionKind::IndentRightLine:
        ExecuteLineOperator(action.kind_, action.count_, action.register_);
        return;

    case ActionKind::PutAfter:
        PutRegister(false, action.count_, action.register_);
        return;

    case ActionKind::PutBefore:
        PutRegister(true, action.count_, action.register_);
        return;

    // ===== 搜索 =====
    case ActionKind::EnterSearchForward:
        //普通搜索, 不是 d/c/y 的 motion.
        operator_search_pending_ = false;
        operator_search_register_.reset();
        StartSearch(false);
        return;

    case ActionKind::EnterSearchBackward:
        //普通搜索, 不是 d/c/y 的 motion.
        operator_search_pending_ = false;
        operator_search_register_.reset();
        StartSearch(true);
        return;

    case ActionKind::SearchNext:
        RepeatSearch(false, action.count_);
        return;

    case ActionKind::SearchPrevious:
        RepeatSearch(true, action.count_);
        return;
    case ActionKind::setMark:
        buffer_.SetMark(action.character_.value(), window_.GetCursor());
        return;
    case ActionKind::JumpMark:
        JumpMark(action.character_.value());
        return;

    // ===== 宏录制和回放 =====
    case ActionKind::StartMacro:
        StartMacro(action.character_.value());
        return;

    case ActionKind::PlayMacro:
        ExecuteMacro(action.character_.value(), action.count_);
        return;

    case ActionKind::PlayLastMacro:
        if (last_recorded_register_ != 0) {
            ExecuteMacro(last_recorded_register_, action.count_);
        }
        return;
    }
}

//Insert模式下Editor对于KeyEvent的处理.
void Editor::HandleInsert(KeyEvent key) {
    //在该函数中你需要同时照顾Buffer和Window的状态
    //1. 若是Escape退出插入模式
    //2. Enter在光标处分行,光标移动到新行开头
    //3. Backspace删除前一个字符;若在行首且不是第一行,则与上一行合并
    //4. 可打印字符和Tab插入当前位置,光标向后移动一列
    //5. 本批新增: Del 删除当前字符;在行尾时合并下一行
    Position pos = window_.GetCursor();

    if (key.code_ == KeyCode::Escape) {
        LeaveInsert();
        return;
    }

    //记录当前 Insert session 的非 Esc 按键, 供 [count]i/I/a/A/o/O 重放.
    if (insert_recording_) {
        insert_keys_.push_back(key);
    }

    if (key.code_ == KeyCode::Enter) {
        buffer_.SplitLine(pos.row_, pos.column_);
        ++pos.row_;
        pos.column_ = 0;
        window_.SetCursor(buffer_, pos, true);
        return;
    }

    if (key.code_ == KeyCode::Backspace) {
        if (pos.column_ >= 1) {
            buffer_.EraseCharacter(pos.row_, pos.column_ - 1);
            --pos.column_;
        } else {
            if (pos.row_ >= 1) {
                pos.column_ = buffer_.GetLineAt(pos.row_ - 1).size();
                buffer_.JoinLine(pos.row_ - 1);
                --pos.row_;
            } else {
                //已经在文件最开头,Backspace 无效果.
                return;
            }
        }

        window_.SetCursor(buffer_, pos, true);
        return;
    }

    // ===== 本批新增: Insert 模式下的 Del =====
    if (key.code_ == KeyCode::Delete) {
        const std::string& line = buffer_.GetLineAt(pos.row_);

        if (pos.column_ < line.size()) {
            //光标指向普通字符或 Tab: 删除当前字符,cursor 留在原 Buffer 位置.
            //如果后面还有字符,它现在指向原来的下一个字符.
            buffer_.EraseCharacter(pos.row_, pos.column_);
            window_.SetCursor(buffer_, pos, true);
        } else if (pos.row_ + 1 < buffer_.GetLineCount()) {
            //光标在行尾: 删除本行与下一行之间的换行, 即把下一行拼上来.
            //cursor 保持在原来的行末位置,也就是拼接后下一行第一个字符之前.
            buffer_.JoinLine(pos.row_);
            window_.SetCursor(buffer_, pos, true);
        }
        //位于整个文件最后一个合法位置时,什么也不做.
        return;
    }

    //可打印 ASCII 或 Tab: 插入到当前插入位置,然后光标右移一格.
    if (key.code_ == KeyCode::Character &&
        (IsPrintable(key.value_) || key.value_ == '\t')) {
        buffer_.InsertCharacter(pos.row_, pos.column_, key.value_);
        ++pos.column_;
        window_.SetCursor(buffer_, pos, true);
    }
}

void Editor::EnterInsert(Position position, char command, std::size_t count) {
    //切换到Insert模式,设置插入位置并清除旧提示;允许光标停在行尾字符之后
    mode_ = Mode::Insert;
    window_.SetCursor(buffer_, position, true);
    message_.clear();

    //只有 i/I/a/A/o/O 需要记录 session 以支持 count.
    insert_command_ = command;
    insert_count_ = count;
    insert_keys_.clear();
    insert_recording_ = true;
}

void Editor::RepeatInsertSessions(char command,
                                  const std::vector<KeyEvent>& keys,
                                  std::size_t remaining) {
    //第一遍 Insert session 已经结束, 这里重复剩下的 count-1 遍.
    //i/I/a/A 重复时从“最后插入字符之后”开始; o/O 重复时在下面再开一行.
    for (std::size_t repeat = 0; repeat < remaining; ++repeat) {
        Position pos;
        if (command == 'o' || command == 'O') {
            pos = {window_.GetCursor().row_ + 1, 0};
            buffer_.InsertLine(pos.row_, "");
        } else {
            pos = window_.GetCursor();
            const std::string& line = buffer_.GetLineAt(pos.row_);
            if (!line.empty() && pos.column_ < line.size()) {
                ++pos.column_;
            }
        }

        //重放时不再记录/不再触发 count 重复.
        EnterInsert(pos, 0, 1);
        insert_recording_ = false;
        for (const KeyEvent& key : keys) {
            HandleInsert(key);
        }
        LeaveInsert();
    }
}

void Editor::LeaveInsert() {
    //从插入位置回到Normal模式的字符位置:不在行首时先左移一列,再限制光标范围
    Position pos = window_.GetCursor();
    if (pos.column_ > 0) {
        --pos.column_;
    }
    mode_ = Mode::Normal;
    window_.SetCursor(buffer_, pos, false);

    if (!insert_recording_) {
        return;
    }

    //结束第一遍 session, 保存重复所需信息.
    const char command = insert_command_;
    const std::size_t count = insert_count_;
    const std::vector<KeyEvent> keys = insert_keys_;

    //记录插入内容, 供 . 重复插入/修改命令时重放.
    if (repeat_kind_ == RepeatKind::Insert ||
        (repeat_kind_ == RepeatKind::Visual && repeat_visual_op_ == 'c')) {
        last_insert_keys_ = keys;
    }

    insert_recording_ = false;
    insert_command_ = 0;
    insert_count_ = 1;
    insert_keys_.clear();

    if (count > 1) {
        RepeatInsertSessions(command, keys, count - 1);
    }
}

void Editor::SaveRepeatState(const EditorAction& action) {
    if (IsInsertCommandAction(action.kind_) ||
        action.kind_ == ActionKind::Change ||
        action.kind_ == ActionKind::ChangeLine) {
        last_change_ = action;
        repeat_kind_ = RepeatKind::Insert;
        last_insert_keys_.clear();
        return;
    }
    if (IsRepeatableModification(action.kind_)) {
        last_change_ = action;
        repeat_kind_ = RepeatKind::Action;
    }
}

void Editor::RepeatLastChange(std::size_t count, bool has_count) {
    if (!last_change_.has_value()) {
        return;
    }

    if (repeat_kind_ == RepeatKind::Insert) {
        const EditorAction original = *last_change_;
        const std::vector<KeyEvent> keys = last_insert_keys_;

        if (!IsInsertCommandAction(original.kind_)) {
            // c / cc / C: 重做修改动作, 再重放 Insert 内容.
            EditorAction first = original;
            if (has_count) {
                first.count_ = count;
                first.has_count_ = true;
            }
            Execute(first);
            for (const KeyEvent& key : keys) {
                HandleInsert(key);
            }
            LeaveInsert();
            last_change_ = original;
            repeat_kind_ = RepeatKind::Insert;
            last_insert_keys_ = keys;
            return;
        }

        const char command = InsertCommandForAction(original.kind_);
        const std::size_t repeat_count =
            has_count ? count : original.count_;

        //先执行第一遍插入命令, 再重放输入内容.
        EditorAction first = original;
        first.count_ = 1;
        first.has_count_ = false;
        Execute(first);
        for (const KeyEvent& key : keys) {
            HandleInsert(key);
        }
        LeaveInsert();

        //count 大于 1 时, 继续重复剩余 session.
        if (repeat_count > 1) {
            RepeatInsertSessions(command, keys, repeat_count - 1);
        }

        //恢复原始记录, 保证再次按 . 仍然使用同一个 count.
        last_change_ = original;
        repeat_kind_ = RepeatKind::Insert;
        last_insert_keys_ = keys;
        return;
    }

    if (repeat_kind_ == RepeatKind::Visual) {
        const char op = repeat_visual_op_;
        const bool linewise = repeat_visual_linewise_;
        const std::size_t size = has_count ? count : repeat_visual_size_;
        const std::vector<KeyEvent> keys = last_insert_keys_;

        EnterVisualExact(linewise, size);
        ApplyVisualOperator(op);
        if (op == 'c') {
            for (const KeyEvent& key : keys) {
                HandleInsert(key);
            }
            LeaveInsert();
        }

        repeat_kind_ = RepeatKind::Visual;
        repeat_visual_op_ = op;
        repeat_visual_linewise_ = linewise;
        repeat_visual_size_ = size;
        last_insert_keys_ = keys;
        return;
    }

    //普通修改命令: 直接重新执行保存的 Action.
    EditorAction copy = *last_change_;
    if (has_count) {
        copy.count_ = count;
        copy.has_count_ = true;
    }
    Execute(copy);
}

Editor::Snapshot Editor::CaptureSnapshot() const {
    return Snapshot{buffer_.SnapshotLines(), window_.GetCursor(),
                    buffer_.IsModified()};
}

void Editor::PerformUndo() {
    if (undo_stack_.empty()) {
        have_pending_snapshot_ = false;
        return;
    }
    if (!have_pending_snapshot_) {
        pending_snapshot_ = CaptureSnapshot();
        have_pending_snapshot_ = true;
    }

    redo_stack_.push_back(pending_snapshot_);
    Snapshot state = undo_stack_.back();
    undo_stack_.pop_back();
    buffer_.RestoreLines(state.lines);
    buffer_.SetModified(state.modified);
    window_.SetCursor(buffer_, state.cursor, false);
    have_pending_snapshot_ = false;
}

void Editor::PerformRedo() {
    if (redo_stack_.empty()) {
        have_pending_snapshot_ = false;
        return;
    }
    if (!have_pending_snapshot_) {
        pending_snapshot_ = CaptureSnapshot();
        have_pending_snapshot_ = true;
    }

    undo_stack_.push_back(pending_snapshot_);
    Snapshot state = redo_stack_.back();
    redo_stack_.pop_back();
    buffer_.RestoreLines(state.lines);
    buffer_.SetModified(state.modified);
    window_.SetCursor(buffer_, state.cursor, false);
    have_pending_snapshot_ = false;
}

void Editor::UpdateLineUndo(const Snapshot& before, const Snapshot& after) {
    if (before.lines.size() != after.lines.size()) {
        line_undo_.clear();
        return;
    }
    for (std::size_t row = 0; row < before.lines.size(); ++row) {
        if (before.lines[row] != after.lines[row] &&
            line_undo_.find(row) == line_undo_.end()) {
            line_undo_[row] = before.lines[row];
        }
    }
}

void Editor::PerformLineUndo() {
    if (line_undo_.empty()) {
        return;
    }
    auto it = line_undo_.find(window_.GetCursor().row_);
    if (it == line_undo_.end() || it->first >= buffer_.GetLineCount()) {
        return;
    }
    buffer_.SetLine(it->first, it->second);
    line_undo_.erase(it);
    window_.SetCursor(buffer_, window_.GetCursor(), false);
}

// ===================== Visual 模式 =====================

void Editor::EnterVisual(bool linewise, std::size_t count, bool has_count) {
    const Position cursor = window_.GetCursor();
    bool use_linewise = linewise;
    std::size_t total = has_count ? count : 1;

    if (has_count && visual_has_last_) {
        use_linewise = visual_last_linewise_;
        total = visual_last_size_ * count;
    }
    total = std::max<std::size_t>(total, 1);

    visual_linewise_ = use_linewise;
    visual_anchor_ = cursor;
    visual_count_ = 0;
    visual_g_pending_ = false;

    const std::string& start_line = buffer_.GetLineAt(cursor.row_);
    const std::size_t start_want =
        BufferColumnToRenderColumn(
            start_line, std::min(cursor.column_, start_line.size()));
    visual_want_ = start_want;
    visual_want_eol_ = false;

    //用正常 motion 扩展选区, 这样 count 和 curswant 的行为一致.
    if (total > 1) {
        if (use_linewise) {
            window_.ApplyMotion(buffer_, Motion::Down, total - 1, true);
            visual_want_ = start_want;
        } else {
            window_.ApplyMotion(buffer_, Motion::Right, total - 1, true);
            const Position pos = window_.GetCursor();
            const std::string& line = buffer_.GetLineAt(pos.row_);
            visual_want_ =
                BufferColumnToRenderColumn(line,
                                           std::min(pos.column_, line.size()));
        }
    }
    mode_ = Mode::Visual;
    message_.clear();
}

void Editor::EnterVisualExact(bool linewise, std::size_t size) {
    const Position cursor = window_.GetCursor();
    visual_linewise_ = linewise;
    visual_anchor_ = cursor;
    visual_count_ = 0;
    visual_g_pending_ = false;

    const std::string& start_line = buffer_.GetLineAt(cursor.row_);
    const std::size_t start_want =
        BufferColumnToRenderColumn(
            start_line, std::min(cursor.column_, start_line.size()));
    visual_want_ = start_want;
    visual_want_eol_ = false;

    if (size > 1) {
        if (linewise) {
            window_.ApplyMotion(buffer_, Motion::Down, size - 1, true);
            visual_want_ = start_want;
        } else {
            window_.ApplyMotion(buffer_, Motion::Right, size - 1, true);
            const Position pos = window_.GetCursor();
            const std::string& line = buffer_.GetLineAt(pos.row_);
            visual_want_ =
                BufferColumnToRenderColumn(line,
                                           std::min(pos.column_, line.size()));
        }
    }
    mode_ = Mode::Visual;
    message_.clear();
}

void Editor::LeaveVisual() {
    Position pos = window_.GetCursor();
    const std::string& line = buffer_.GetLineAt(pos.row_);
    if (line.empty()) {
        if (pos.column_ != 0) {
            pos.column_ = 0;
            window_.SetCursor(buffer_, pos, false);
        }
    } else if (pos.column_ >= line.size()) {
        pos.column_ = line.size() - 1;
        window_.SetCursor(buffer_, pos, false);
    }
    mode_ = Mode::Normal;
    visual_count_ = 0;
    visual_g_pending_ = false;
    visual_want_eol_ = false;
}

void Editor::UpdateVisualLast() {
    Position start = visual_anchor_;
    Position end = window_.GetCursor();
    if (end.row_ < start.row_ ||
        (end.row_ == start.row_ && end.column_ < start.column_)) {
        std::swap(start, end);
    }

    std::size_t size = 1;
    if (visual_linewise_) {
        size = end.row_ - start.row_ + 1;
    } else {
        TextRange range;
        range.start = start;
        range.end = end;
        range.linewise = false;
        range.inclusive = true;
        range.end_newline_allowed = true;
        size = ExtractRangeText(buffer_, range).size();
    }

    visual_has_last_ = true;
    visual_last_linewise_ = visual_linewise_;
    visual_last_size_ = std::max<std::size_t>(size, 1);
}

void Editor::ApplyVisualOperator(char op) {
    Position start = visual_anchor_;
    Position end = window_.GetCursor();
    if (end.row_ < start.row_ ||
        (end.row_ == start.row_ && end.column_ < start.column_)) {
        std::swap(start, end);
    }
    UpdateVisualLast();

    if (op == 'd' || op == 'c' || op == '~' || op == '<' || op == '>') {
        repeat_kind_ = RepeatKind::Visual;
        repeat_visual_op_ = op;
        repeat_visual_linewise_ = visual_linewise_;
        repeat_visual_size_ = visual_last_size_;
        last_insert_keys_.clear();
    }

    TextRange range;
    if (visual_linewise_) {
        range.start = {start.row_, 0};
        range.end = {end.row_, 0};
        range.linewise = true;
        range.inclusive = false;
    } else {
        range.start = start;
        range.end = end;
        range.linewise = false;
        range.inclusive = true;
        range.end_newline_allowed = true;
    }

    if (op == '~') {
        const std::size_t first = range.start.row_;
        const std::size_t last = range.end.row_;
        for (std::size_t row = first; row <= last; ++row) {
            std::string line = buffer_.GetLineAt(row);
            std::size_t from = 0;
            std::size_t to = line.size();
            if (!visual_linewise_) {
                if (row == range.start.row_) {
                    from = range.start.column_;
                }
                if (row == range.end.row_ && range.end.column_ < line.size()) {
                    to = range.end.column_ + 1;
                }
            }
            bool changed = false;
            for (std::size_t i = from; i < to && i < line.size(); ++i) {
                const unsigned char value =
                    static_cast<unsigned char>(line[i]);
                if (std::islower(value)) {
                    line[i] = static_cast<char>(std::toupper(value));
                    changed = true;
                } else if (std::isupper(value)) {
                    line[i] = static_cast<char>(std::tolower(value));
                    changed = true;
                }
            }
            if (changed) {
                buffer_.SetLine(row, std::move(line));
            }
        }
        window_.SetCursor(buffer_, range.start, false);
        LeaveVisual();
        return;
    }

    if (op == '<' || op == '>') {
        TextRange indent_range;
        indent_range.start = {range.start.row_, 0};
        indent_range.end = {range.end.row_, 0};
        indent_range.linewise = true;
        ApplyIndentRange(buffer_, window_, indent_range, op == '>');
        LeaveVisual();
        return;
    }

    RegisterEntry& target = RegisterFor(std::nullopt);

    if (range.linewise) {
        const std::string text = ExtractRangeText(buffer_, range);
        if (op == 'y') {
            target = {text, true};
            window_.SetCursor(buffer_, range.start, false);
            LeaveVisual();
            return;
        }
        if (op == 'd') {
            target = {text, true};
            const Position next =
                DeleteLineRange(buffer_, range.start.row_, range.end.row_);
            window_.SetCursor(buffer_, next, false);
            LeaveVisual();
            return;
        }
        if (op == 'c') {
            target = {text, true};
            const Position next =
                ChangeLineRange(buffer_, range.start.row_, range.end.row_);
            LeaveVisual();
            EnterInsert(next);
            return;
        }
    }

    const bool empty = RangeIsEmpty(buffer_, range);
    if (op == 'y') {
        if (!empty) {
            const std::string text = ExtractRangeText(buffer_, range);
            target = {text, false};
        }
        window_.SetCursor(buffer_, range.start, false);
        LeaveVisual();
        return;
    }
    if (op == 'd') {
        if (!empty) {
            const std::string text = ExtractRangeText(buffer_, range);
            target = {text, false};
            DeleteCharRange(buffer_, range);
        }
        window_.SetCursor(buffer_, range.start, false);
        LeaveVisual();
        return;
    }
    if (op == 'c') {
        if (!empty) {
            const std::string text = ExtractRangeText(buffer_, range);
            target = {text, false};
            DeleteCharRange(buffer_, range);
        }
        const Position position = range.start;
        LeaveVisual();
        EnterInsert(position);
        return;
    }
    LeaveVisual();
}

void Editor::HandleVisual(KeyEvent key) {
    if (key.code_ == KeyCode::Escape) {
        UpdateVisualLast();
        LeaveVisual();
        return;
    }
    if (key.code_ != KeyCode::Character) {
        return;
    }

    const char value = key.value_;

    auto sync_visual_want = [&]() {
        const Position pos = window_.GetCursor();
        const std::string& line = buffer_.GetLineAt(pos.row_);
        visual_want_ =
            BufferColumnToRenderColumn(line,
                                       std::min(pos.column_, line.size()));
        visual_want_eol_ = false;
    };

    if (visual_g_pending_) {
        visual_g_pending_ = false;
        if (value == 'g') {
            const std::size_t count = visual_count_ == 0 ? 1 : visual_count_;
            window_.ApplyMotion(buffer_, Motion::FileStart, count,
                                visual_count_ != 0);
            sync_visual_want();
            visual_count_ = 0;
            return;
        }
        if (value == 'e') {
            const std::size_t count = visual_count_ == 0 ? 1 : visual_count_;
            window_.ApplyMotion(buffer_, Motion::WordEndBackward, count,
                                visual_count_ != 0);
            sync_visual_want();
            visual_count_ = 0;
            return;
        }
        if (value == 'E') {
            const std::size_t count = visual_count_ == 0 ? 1 : visual_count_;
            window_.ApplyMotion(buffer_, Motion::BigWordEndBackward, count,
                                visual_count_ != 0);
            sync_visual_want();
            visual_count_ = 0;
            return;
        }
    }

    if (value == 'v' || value == 'V') {
        if (value == 'v') {
            if (visual_linewise_) {
                visual_linewise_ = false;
            } else {
                UpdateVisualLast();
                LeaveVisual();
                return;
            }
        } else {
            if (visual_linewise_) {
                UpdateVisualLast();
                LeaveVisual();
                return;
            }
            visual_linewise_ = true;
        }
        visual_count_ = 0;
        return;
    }

    if (value == 'd' || value == 'c' || value == 'y' ||
        value == '~' || value == '<' || value == '>') {
        ApplyVisualOperator(value);
        return;
    }

    if (value >= '1' && value <= '9') {
        const std::size_t digit = static_cast<std::size_t>(value - '0');
        visual_count_ = visual_count_ == 0 ? digit : visual_count_ * 10 + digit;
        return;
    }
    if (value == '0') {
        if (visual_count_ == 0) {
            window_.ApplyMotion(buffer_, Motion::LineStart, 1, false);
            sync_visual_want();
        } else {
            visual_count_ *= 10;
        }
        return;
    }
    if (value == 'g') {
        visual_g_pending_ = true;
        return;
    }

    const std::size_t step = visual_count_ == 0 ? 1 : visual_count_;

    if (value == '$') {
        const Position pos = window_.GetCursor();
        const std::size_t max_row = buffer_.GetLineCount() - 1;
        std::size_t target_row = pos.row_;
        if (step - 1 > max_row - pos.row_) {
            target_row = max_row;
        } else {
            target_row = pos.row_ + step - 1;
        }
        const std::string& line = buffer_.GetLineAt(target_row);
        window_.SetCursor(buffer_, {target_row, line.size()}, true);
        visual_want_ = BufferColumnToRenderColumn(line, line.size());
        visual_want_eol_ = true;
        visual_count_ = 0;
        return;
    }

    if (value == 'h' || value == 'l') {
        Position pos = window_.GetCursor();
        const std::string& line = buffer_.GetLineAt(pos.row_);
        bool moved = false;
        if (value == 'h') {
            for (std::size_t i = 0; i < step && pos.column_ > 0; ++i) {
                --pos.column_;
                moved = true;
            }
            if (moved) {
                window_.SetCursor(buffer_, pos, false);
                visual_want_ =
                    BufferColumnToRenderColumn(line, pos.column_);
                visual_want_eol_ = false;
            }
        } else {
            for (std::size_t i = 0; i < step && pos.column_ < line.size(); ++i) {
                ++pos.column_;
                moved = true;
            }
            if (moved) {
                const bool at_newline = pos.column_ == line.size();
                window_.SetCursor(buffer_, pos, at_newline);
                visual_want_ =
                    BufferColumnToRenderColumn(
                        line, std::min(pos.column_, line.size()));
                visual_want_eol_ = at_newline && !line.empty();
            }
        }
        visual_count_ = 0;
        return;
    }

    if (value == 'j' || value == 'k') {
        const Position pos = window_.GetCursor();
        const std::size_t max_row = buffer_.GetLineCount() - 1;
        std::size_t target_row = pos.row_;
        if (value == 'j') {
            target_row = step > max_row - pos.row_ ? max_row : pos.row_ + step;
        } else {
            target_row = step > pos.row_ ? 0 : pos.row_ - step;
        }
        if (target_row != pos.row_) {
            const std::string& target_line = buffer_.GetLineAt(target_row);
            std::size_t target_col;
            if (visual_want_eol_) {
                target_col = target_line.size();
            } else {
                target_col =
                    RenderColumnToBufferColumn(target_line, visual_want_);
                if (target_col >= target_line.size()) {
                    target_col =
                        target_line.empty() ? 0 : target_line.size() - 1;
                }
            }
            window_.SetCursor(buffer_, {target_row, target_col},
                              target_col >= target_line.size());
        }
        visual_count_ = 0;
        return;
    }

    Motion motion;
    bool valid = true;
    switch (value) {
    case 'h': motion = Motion::Left; break;
    case 'j': motion = Motion::Down; break;
    case 'k': motion = Motion::Up; break;
    case 'l': motion = Motion::Right; break;
    case 'w': motion = Motion::WordForward; break;
    case 'e': motion = Motion::WordEnd; break;
    case 'b': motion = Motion::WordBackward; break;
    case 'W': motion = Motion::BigWordForward; break;
    case 'E': motion = Motion::BigWordEnd; break;
    case 'B': motion = Motion::BigWordBackward; break;
    case '$': motion = Motion::LineEnd; break;
    case '^': motion = Motion::FirstNonBlank; break;
    case 'G': motion = Motion::FileEnd; break;
    case '%': motion = Motion::Percent; break;
    default: valid = false; break;
    }
    if (!valid) {
        visual_count_ = 0;
        return;
    }

    const std::size_t count = visual_count_ == 0 ? 1 : visual_count_;
    window_.ApplyMotion(buffer_, motion, count, visual_count_ != 0);
    sync_visual_want();
    visual_count_ = 0;
}

// ===================== 以下为本批新增的 Normal 编辑动作 =====================

void Editor::JoinLines(std::size_t count) {
    /*
    J 的规则:
    - J 和 1J 都合并当前行与下一行;
    - [count]J 合并从当前行开始的 max(2,count) 行;
    - 当前行已经是最后一行时无效果;
    - 每一步把下一行前导空格/Tab 去掉,按课程规则决定是否补一个空格,
      再把剩余内容拼到当前累计结果后面;
    - 最终光标位于"最后一次拼接之前累计结果的长度"处,
      也就是最后一次新加空格/新接入内容的位置. 若超过合法列, SetCursor 会钳到行末.

    例子1:
      行1: foo
      行2: bar
      在行1按 J 后变成一行 "foo bar", 光标停在中间的空格上.
      如果再按 x, 就会删掉这个空格, 结果变成 "foobar".

    例子2:
      行1: ab
      行2: cd
      按 J 后是 "ab cd", 光标在空格上.

    例子3:
      行1: a
      行2: "   )x" (前面有空格, 后面以右括号开头)
      按 J 后下一行的前导空格被去掉; 因为下一个字符是 ')', 不会补空格,
      结果是 "a)x".

    例子4:
      行1: "a "
      行2: " b"
      去掉行2开头的空格后剩下 "b"; 行1末尾本来就有空格,
      所以不会再补空格. 最终结果是 "a b"(只有一个空格).

    例子5:
      行1: a
      行2: "   " (只有空格)
      去掉行2前导空格后为空, 不会补空格, 结果仍然是 "a".
    */
    const std::size_t row = window_.GetCursor().row_;
    const std::size_t line_count = buffer_.GetLineCount();

    if (row + 1 >= line_count) {
        return; //已经是最后一行,不能合并.
    }

    const std::size_t lines_to_join = std::max<std::size_t>(2, count);
    const std::size_t joins =
        std::min(lines_to_join - 1, line_count - row - 1);

    std::size_t last_before_length = 0;

    for (std::size_t step = 0; step < joins; ++step) {
        std::string current = buffer_.GetLineAt(row);
        const std::string& next = buffer_.GetLineAt(row + 1);

        //去掉下一行开头的全部空格/Tab.
        const std::size_t first = next.find_first_not_of(" \t");
        const std::string tail =
            (first == std::string::npos) ? std::string() : next.substr(first);

        //这是"本次拼接之前累计结果"的字节长度.
        //循环结束时它自然就是最后一次拼接前的长度.
        last_before_length = current.size();

        if (!tail.empty()) {
            //需要分隔空格的条件(课程规定):
            //累计结果非空、末尾不是空格/Tab、且下一行第一个字符不是 ')'.
            if (!current.empty() &&
                current.back() != ' ' && current.back() != '\t' &&
                tail.front() != ')') {
                current.push_back(' ');
            }
            current += tail;
        }

        //把当前行换成拼接后的结果,再删除下一行.
        buffer_.SetLine(row, current);
        buffer_.EraseLine(row + 1);
    }

    //最终光标列: 最后一次拼接前的累计长度.
    //若这个值等于最终行长,SetCursor 会把它限制到最后一个字符.
    Position target{row, last_before_length};
    window_.SetCursor(buffer_, target, false);
}

void Editor::ReplaceCharacter(char value, std::size_t count) {
    /*
    [count]r{char}:
    - 从光标开始替换当前行内 count 个字符;
    - 可用字符数少于 count 时整条命令失败, 文本、光标、curswant 都不变;
    - 成功后光标停在最后一个被替换的字符上, 并更新 curswant;
    - 即使替换成原字符, 也算一次编辑(SetLine 会设置 modified_);
    - r 不写 register, 也不是 operator.

    例子1: 行内容 "abcdef", 光标在 'c'(下标2)
      3rX -> 从 c 开始把 c,d,e 三个字符都替换成 X
             结果 "abXXXf", 光标停在最后一个被替换的 X 上(下标4)

    例子2: 行内容 "abc", 光标在最后一个字符 'c'(下标2)
      2rX -> 从 c 开始只剩1个字符, 不够2个, 所以整条命令失败;
             文本不变, 光标也不动

    例子3: 行内容 "abc", 光标在 'a'
      ra -> 把 'a' 替换成 'a' 本身, 内容看起来没变,
            但这是一次编辑, 所以 modified 仍会被设为 true; 之后 :q 会拒绝退出

    例子4: 按 r 后紧接着按 Esc
      替换字符还没有输入, 命令被取消, 文本不变
    */
    const Position pos = window_.GetCursor();
    std::string line = buffer_.GetLineAt(pos.row_);

    //空行没有可替换字符, 按"无效果"处理.
    if (line.empty()) {
        return;
    }

    //正常光标 pos.column_ < line.size(). 剩余字符不够时整条命令失败.
    const std::size_t available = line.size() - pos.column_;
    if (count > available) {
        return;
    }

    for (std::size_t i = 0; i < count; ++i) {
        line[pos.column_ + i] = value;
    }

    buffer_.SetLine(pos.row_, std::move(line));

    //光标停在最后一个被替换的字符上.
    Position target{pos.row_, pos.column_ + count - 1};
    window_.SetCursor(buffer_, target, false);
}

void Editor::DeleteCharacter(std::size_t count, std::optional<char> reg) {
    /*
    [count]x:
    - 删除当前行从光标开始最多 count 个字符, 不跨行;
    - 删到行尾时, 光标到删除后该行最后一个字符; 删空则到0列;
    - 未删到行尾时, 光标保持原列, 此时指向后面的字符;
    - 实际删除的文本写入 unnamed register(字符级).

    例子: 行内容 "abcdef", 光标在 'c'(下标2)
      x   -> 删除 'c', 结果 "abdef", 光标仍在下标2, 也就是原来的 'd' 上
      2x  -> 删除 'c','d', 结果 "abef", 光标仍在下标2, 也就是原来的 'e' 上
      99x -> 最多删到行尾, 结果 "ab", 光标移到新的最后一个字符 'b' 上
      当前行是空行时按 x -> 什么也不做
    */
    const Position pos = window_.GetCursor();
    std::string line = buffer_.GetLineAt(pos.row_);

    if (line.empty()) {
        return;
    }

    const std::size_t remaining = line.size() - pos.column_;
    const std::size_t deleted = std::min(count, remaining);
    if (deleted == 0) {
        return;
    }

    //保存被删除文本,供以后 p/P 使用. 顺序就是原文本从左到右的顺序.
    StoreRegister(reg, {line.substr(pos.column_, deleted), false});

    line.erase(pos.column_, deleted);
    buffer_.SetLine(pos.row_, std::move(line));

    //SetCursor 会在删除到行尾/清空行时自动把列钳到合法位置.
    window_.SetCursor(buffer_, {pos.row_, pos.column_}, false);
}

void Editor::DeleteCharacterBefore(std::size_t count, std::optional<char> reg) {
    /*
    [count]X:
    - 删除光标左侧最多 count 个字符, 不跨行;
    - 光标已在行首或空行时无效果;
    - 删除后光标左移实际删除的字符数, 仍停留在原来指向的那个字符上;
    - 实际删除的文本写入 unnamed register(字符级).

    例子: 行内容 "abcdef", 光标在 'c'(下标2)
      X   -> 删除光标前面的 'b', 结果 "acdef", 光标移到下标1, 仍指向 'c'
      2X  -> 删除 'a','b', 结果 "cdef", 光标移到下标0, 仍指向 'c'
      99X -> 最多删到行首, 结果 "cdef", 光标到下标0
      光标已经在行首时按 X -> 什么也不做
    */
    const Position pos = window_.GetCursor();
    std::string line = buffer_.GetLineAt(pos.row_);

    if (line.empty() || pos.column_ == 0) {
        return;
    }

    const std::size_t deleted = std::min(count, pos.column_);
    if (deleted == 0) {
        return;
    }

    const std::size_t start = pos.column_ - deleted;
    StoreRegister(reg, {line.substr(start, deleted), false});

    line.erase(start, deleted);
    buffer_.SetLine(pos.row_, std::move(line));

    //原光标字符现在位于 start 列,所以光标也左移到 start.
    window_.SetCursor(buffer_, {pos.row_, start}, false);
}

void Editor::ToggleCase(std::size_t count) {
    /*
    [count]~:
    - 从光标开始翻转当前行内最多 count 个字符的大小写;
    - 不跨行;
    - 其他字符保持不变但也消耗一次计数;
    - 光标移动到处理范围之后的字符; 处理到行末则停在行末最后一个字符;
    - 全部字符都不是字母时, 光标可以移动, 但不算文本修改.

    例子1: 行内容 "aBc123", 光标在 'a'
      4~ -> 依次处理 a, B, c, 1:
            a->A, B->b, c->C, '1'不变
            结果 "AbC123", 光标移动到处理范围之后的 '2' 上
            此时再按 x 会删除 '2', 得到 "AbC13"

    例子2: 行内容 "123", 光标在 '1'
      ~ -> '1'不是字母,文本不变;但光标会移动到下一个字符 '2'
           modified 保持 false, 因为它不算文本修改

    例子3: 行内容 "abc", 光标在 'c' 上
      ~ -> 'c'翻成'C', 已经到行末, 光标仍停在最后一个字符 'C' 上
    */
    const Position pos = window_.GetCursor();
    std::string line = buffer_.GetLineAt(pos.row_);

    if (line.empty()) {
        return;
    }

    const std::size_t available = line.size() - pos.column_;
    const std::size_t processed = std::min(count, available);
    //记下原行长度. 下面 SetLine 会把 line move 走,之后再读 line.size() 就不可靠了.
    const std::size_t line_length = line.size();

    bool changed = false;
    for (std::size_t i = 0; i < processed; ++i) {
        char& ch = line[pos.column_ + i];

        if (ch >= 'a' && ch <= 'z') {
            ch = static_cast<char>(ch - 'a' + 'A');
            changed = true;
        } else if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
            changed = true;
        }
        //其他字符保持不变,但循环仍然消耗计数.
    }

    //只有真的翻转了字母才修改 Buffer 并设置 modified_.
    //如果全是标点/数字,文本内容不变,不算文本修改.
    if (changed) {
        buffer_.SetLine(pos.row_, std::move(line));
    }

    //处理范围之后的字符. 如果已经处理到行末, 停在最后一个字符.
    std::size_t target_column = pos.column_ + processed;
    if (target_column >= line_length) {
        target_column = line_length - 1;
    }

    window_.SetCursor(buffer_, {pos.row_, target_column}, false);
}

void Editor::ExecuteOperator(ActionKind kind, Motion motion,
                             std::size_t count, bool has_count,
                             std::optional<char> reg,
                             std::optional<Position> forced_target) {
    const Position origin = window_.GetCursor();
    const std::size_t line_count = buffer_.GetLineCount();
    RegisterEntry& target_register = RegisterFor(reg);

    // cw/cW: 光标在非空白字符上时, 等价于 ce/cE.
    if (kind == ActionKind::Change &&
        (motion == Motion::WordForward || motion == Motion::BigWordForward)) {
        const std::string& line = buffer_.GetLineAt(origin.row_);
        if (origin.column_ < line.size() && !IsBlankChar(line[origin.column_])) {
            motion = motion == Motion::WordForward
                         ? Motion::WordEnd
                         : Motion::BigWordEnd;
        }
    }

    // motion 失败时整条命令取消.
    if (motion == Motion::Down && origin.row_ + 1 >= line_count) {
        return;
    }
    if (motion == Motion::Up && origin.row_ == 0) {
        return;
    }
    if (motion == Motion::LineEnd && origin.row_ + 1 == line_count && count > 1) {
        return;
    }

    // 计算 motion 的目标位置. 标准移动直接借用一个 Window 副本模拟,
    // 真正光标先不动; 只有范围确定后才更新文本和光标.
    Position target;
    if (forced_target.has_value()) {
        //搜索输入完成后, 目标位置已经由 ExecuteSearch 算好.
        target = *forced_target;
    } else if (motion == Motion::SearchForward ||
               motion == Motion::SearchBackward) {
        //d/c/y 后接 / 或 ?: 先进入搜索输入模式.
        //搜索串提交后, ExecuteSearch 会再次调用 ExecuteOperator 并传入目标位置.
        operator_search_pending_ = true;
        operator_search_kind_ = kind;
        operator_search_motion_ = motion;
        operator_search_count_ = count;
        operator_search_has_count_ = has_count;
        operator_search_register_ = reg;
        StartSearch(motion == Motion::SearchBackward);
        return;
    } else if (motion == Motion::SearchNext ||
               motion == Motion::SearchPrevious) {
        if (last_search_.empty()) {
            return;
        }
        const bool backward =
            motion == Motion::SearchPrevious ? !last_search_backward_
                                             : last_search_backward_;
        const std::optional<Position> found =
            FindSearchTarget(last_search_, backward, count);
        if (!found.has_value()) {
            return;
        }
        target = *found;
    } else if (motion == Motion::Percent) {
        // % 可能失败(没有括号、括号没配对、count 不在 1..100).
        // 先在 Window 副本上算目标, 失败就取消整条 d/c/y 命令.
        Window moved = window_;
        if (!moved.TryPercent(buffer_, count, has_count)) {
            return;
        }
        target = moved.GetCursor();
    } else if (motion == Motion::Right) {
        const std::string& line = buffer_.GetLineAt(origin.row_);
        target = {origin.row_, std::min(origin.column_ + count, line.size())};
    } else if (motion == Motion::Left) {
        target = {origin.row_, origin.column_ > count ? origin.column_ - count : 0};
    } else {
        Window moved = window_;
        moved.ApplyMotion(buffer_, motion, count, has_count);
        target = moved.GetCursor();
    }

    const bool linewise = motion == Motion::Down || motion == Motion::Up ||
                          motion == Motion::FileStart || motion == Motion::FileEnd ||
                          (motion == Motion::Percent && has_count);
    const bool inclusive = motion == Motion::LineEnd ||
                           motion == Motion::WordEnd || motion == Motion::BigWordEnd ||
                           (motion == Motion::Percent && !has_count);
    const bool word_forward = motion == Motion::WordForward ||
                              motion == Motion::BigWordForward;

    auto make_range = [&]() {
        TextRange range;
        if (origin < target) {
            range.start = origin;
            range.end = target;
        } else {
            range.start = target;
            range.end = origin;
        }
        range.linewise = linewise;
        range.inclusive = inclusive;
        return range;
    };

    TextRange range = make_range();

    // w/W 的行尾特例: 范围不包含换行符.
    // 这个规则要先于 d 的自动行级转换, 否则 "\"a\" + 空行" 上的 dw
    // 会被错误地变成整行删除.
    if (!range.linewise && word_forward) {
        Position adjusted = target;
        if (!window_.HasNextWordStart(buffer_, motion, count)) {
            adjusted = {target.row_, buffer_.GetLineAt(target.row_).size()};
        } else if (target.row_ > origin.row_ &&
                   !IsBlankText(buffer_.GetLineAt(target.row_ - 1))) {
            adjusted = {target.row_ - 1,
                        buffer_.GetLineAt(target.row_ - 1).size()};
        }
        target = adjusted;
        range = make_range();
    }

    // d 的自动行级特例: 字符级范围跨行时, 可能转成整行删除.
    if (kind == ActionKind::Delete && ShouldAutoLinewise(buffer_, range)) {
        range.linewise = true;
        range.inclusive = false;
    }

    // ===== 缩进 operator =====
    if (kind == ActionKind::IndentLeft || kind == ActionKind::IndentRight) {
        ApplyIndentRange(buffer_, window_, range,
                         kind == ActionKind::IndentRight);
        return;
    }

    // ===== 行级范围 =====
    if (range.linewise) {
        const std::string text = ExtractRangeText(buffer_, range);

        if (kind == ActionKind::Delete) {
            StoreRegister(reg, {text, true});
            const Position next =
                DeleteLineRange(buffer_, range.start.row_, range.end.row_);
            window_.SetCursor(buffer_, next, false);
            return;
        }

        if (kind == ActionKind::Change) {
            StoreRegister(reg, {text, true});
            const Position next =
                ChangeLineRange(buffer_, range.start.row_, range.end.row_);
            EnterInsert(next);
            return;
        }

        // y: 范围起点就是光标最终位置.
        StoreRegister(reg, {text, true});
        window_.SetCursor(buffer_, range.start, false);
        return;
    }

    // ===== 字符级范围 =====
    const bool empty = RangeIsEmpty(buffer_, range);

    if (kind == ActionKind::Delete) {
        if (empty) {
            return;
        }
        const std::string text = ExtractRangeText(buffer_, range);
        StoreRegister(reg, {text, false});
        DeleteCharRange(buffer_, range);
        window_.SetCursor(buffer_, range.start, false);
        return;
    }

    if (kind == ActionKind::Change) {
        if (!empty) {
            const std::string text = ExtractRangeText(buffer_, range);
            StoreRegister(reg, {text, false});
            DeleteCharRange(buffer_, range);
        }
        EnterInsert(empty ? origin : range.start);
        return;
    }

    // y: 空范围不覆盖寄存器, 也不移动光标.
    if (empty) {
        return;
    }
    const std::string text = ExtractRangeText(buffer_, range);
    StoreRegister(reg, {text, false});
    window_.SetCursor(buffer_, range.start, false);
}

void Editor::ExecuteTextObjectOperator(ActionKind kind, char object,
                                       bool inner, std::size_t count,
                                       std::optional<char> reg) {
    const Position origin = window_.GetCursor();
    const std::optional<TextRange> found =
        FindTextObjectRange(buffer_, origin, object, inner, count);
    if (!found.has_value()) {
        return;
    }
    TextRange range = *found;
    RegisterEntry& target_register = RegisterFor(reg);

    if (range.linewise) {
        const std::string text = ExtractRangeText(buffer_, range);
        if (kind == ActionKind::Delete) {
            StoreRegister(reg, {text, true});
            const Position next =
                DeleteLineRange(buffer_, range.start.row_, range.end.row_);
            window_.SetCursor(buffer_, next, false);
            return;
        }
        if (kind == ActionKind::Change) {
            StoreRegister(reg, {text, true});
            const Position next =
                ChangeLineRange(buffer_, range.start.row_, range.end.row_);
            EnterInsert(next);
            return;
        }
        StoreRegister(reg, {text, true});
        window_.SetCursor(buffer_, range.start, false);
        return;
    }

    const bool empty = RangeIsEmpty(buffer_, range);
    if (kind == ActionKind::Delete) {
        if (empty) {
            return;
        }
        const std::string text = ExtractRangeText(buffer_, range);
        StoreRegister(reg, {text, false});
        DeleteCharRange(buffer_, range);
        window_.SetCursor(buffer_, range.start, false);
        return;
    }
    if (kind == ActionKind::Change) {
        if (!empty) {
            const std::string text = ExtractRangeText(buffer_, range);
            StoreRegister(reg, {text, false});
            DeleteCharRange(buffer_, range);
        }
        EnterInsert(empty ? origin : range.start);
        return;
    }
    if (empty) {
        return;
    }
    const std::string text = ExtractRangeText(buffer_, range);
    StoreRegister(reg, {text, false});
    window_.SetCursor(buffer_, range.start, false);
}

void Editor::ExecuteLineOperator(ActionKind kind, std::size_t count,
                                 std::optional<char> reg) {
    const Position origin = window_.GetCursor();
    const std::size_t last =
        std::min(origin.row_ + count - 1, buffer_.GetLineCount() - 1);
    RegisterEntry& target_register = RegisterFor(reg);

    TextRange range;
    range.start = origin;
    range.end = {last, 0};
    range.linewise = true;

    // ===== 缩进 doubled operator =====
    if (kind == ActionKind::IndentLeftLine ||
        kind == ActionKind::IndentRightLine) {
        ApplyIndentRange(buffer_, window_, range,
                         kind == ActionKind::IndentRightLine);
        return;
    }

    const std::string text = ExtractRangeText(buffer_, range);

    if (kind == ActionKind::YankLine) {
        StoreRegister(reg, {text, true});
        return;
    }

    StoreRegister(reg, {text, true});

    if (kind == ActionKind::DeleteLine) {
        const Position next = DeleteLineRange(buffer_, origin.row_, last);
        window_.SetCursor(buffer_, next, false);
        return;
    }

    const Position next = ChangeLineRange(buffer_, origin.row_, last);
    EnterInsert(next);
}

void Editor::PutRegister(bool before, std::size_t count,
                         std::optional<char> reg) {
    const RegisterEntry& source = RegisterFor(reg);
    if (!source.linewise && source.text.empty()) {
        return;
    }

    const Position pos = window_.GetCursor();

    // 行级粘贴: 逐行插入 register 保存的行.
    if (source.linewise) {
        const std::vector<std::string> base = SplitLines(source.text);
        const std::size_t first_row = before ? pos.row_ : pos.row_ + 1;
        std::size_t inserted = 0;

        for (std::size_t repeat = 0; repeat < count; ++repeat) {
            for (const std::string& line : base) {
                buffer_.InsertLine(first_row + inserted, line);
                ++inserted;
            }
        }

        const std::size_t cursor_column =
            FirstNonBlankColumn(buffer_.GetLineAt(first_row));
        window_.SetCursor(buffer_, {first_row, cursor_column}, false);
        return;
    }

    // 字符级粘贴: 先重复 count 次, 再按光标之前/之后插入.
    std::string text;
    for (std::size_t repeat = 0; repeat < count; ++repeat) {
        text += source.text;
    }

    const std::string& line = buffer_.GetLineAt(pos.row_);
    const std::size_t insert_column =
        before ? pos.column_
               : (line.empty() ? 0 : std::min(pos.column_ + 1, line.size()));

    const std::string prefix = line.substr(0, insert_column);
    const std::string suffix = line.substr(insert_column);
    const std::vector<std::string> parts = SplitLines(text);

    if (parts.size() == 1) {
        buffer_.SetLine(pos.row_, prefix + parts[0] + suffix);
        window_.SetCursor(
            buffer_, {pos.row_, insert_column + parts[0].size() - 1}, false);
        return;
    }

    buffer_.SetLine(pos.row_, prefix + parts[0]);
    for (std::size_t i = 1; i < parts.size(); ++i) {
        std::string value = parts[i];
        if (i + 1 == parts.size()) {
            value += suffix;
        }
        buffer_.InsertLine(pos.row_ + i, std::move(value));
    }

    const std::size_t last_row = pos.row_ + parts.size() - 1;
    const std::size_t last_column =
        parts.back().empty() ? 0 : parts.back().size() - 1;
    window_.SetCursor(buffer_, {last_row, last_column}, false);
}

Editor::RegisterEntry& Editor::RegisterFor(std::optional<char> name) {
    if (name.has_value() && *name >= 'a' && *name <= 'z') {
        return named_registers_[*name - 'a'];
    }
    return unnamed_register_;
}

const Editor::RegisterEntry& Editor::RegisterFor(
    std::optional<char> name) const {
    if (name.has_value() && *name >= 'a' && *name <= 'z') {
        return named_registers_[*name - 'a'];
    }
    return unnamed_register_;
}

void Editor::StoreRegister(std::optional<char> name, RegisterEntry entry) {
    if (name.has_value() && *name >= 'a' && *name <= 'z') {
        named_registers_[*name - 'a'] = entry;
    }
    unnamed_register_ = entry;
}

void Editor::StartMacro(char name) {
    if (name < 'a' || name > 'z') {
        return;
    }
    recording_ = true;
    recording_register_ = name;
    recording_keys_.clear();
}

void Editor::StopMacro() {
    if (!recording_) {
        return;
    }
    RegisterEntry& reg = RegisterFor(recording_register_);
    reg.text = recording_keys_;
    reg.linewise = false;
    last_recorded_register_ = recording_register_;
    recording_ = false;
    recording_register_ = 0;
    recording_keys_.clear();
}

void Editor::RecordMacroKey(KeyEvent key) {
    AppendMacroKey(recording_keys_, key);
}

void Editor::ExecuteMacro(char name, std::size_t count) {
    if (name < 'a' || name > 'z') {
        return;
    }
    const RegisterEntry& reg = RegisterFor(name);
    const std::vector<KeyEvent> keys = DecodeMacroKeys(reg.text);
    if (keys.empty()) {
        return;
    }

    //回放期间不再把回放出来的按键写进当前录制中的宏.
    const bool previous = replaying_macro_;
    replaying_macro_ = true;
    for (std::size_t repeat = 0; repeat < count && running_; ++repeat) {
        for (const KeyEvent& key : keys) {
            if (!running_) {
                break;
            }
            ProcessKey(key);
        }
    }
    replaying_macro_ = previous;
}

// ===================== 搜索 / ? n N =====================

void Editor::StartSearch(bool backward) {
    mode_ = Mode::Search;
    search_backward_ = backward;
    command_.clear();
    message_.clear();
}

void Editor::HandleSearch(KeyEvent key) {
    if (key.code_ == KeyCode::Escape) {
        mode_ = Mode::Normal;
        command_.clear();
        //如果是 d/c/y 后接 / 或 ?, Esc 要取消整条 operator.
        operator_search_pending_ = false;
        operator_search_register_.reset();
        return;
    }
    if (key.code_ == KeyCode::Enter) {
        ExecuteSearch();
        return;
    }
    // 搜索框只接受可打印 ASCII, 其余控制键忽略.
    if (key.code_ == KeyCode::Character && IsPrintable(key.value_)) {
        command_ += key.value_;
    }
}

void Editor::ExecuteSearch() {
    const std::string query = command_;
    const bool backward = search_backward_;

    command_.clear();
    mode_ = Mode::Normal;

    if (!query.empty()) {
        last_search_ = query;
        last_search_backward_ = backward;
    } else {
        if (last_search_.empty()) {
            //空串且没有历史搜索: 失败. 若在 operator 中, 取消 operator.
            operator_search_pending_ = false;
            operator_search_register_.reset();
            return;
        }
        last_search_backward_ = backward;
    }

    if (operator_search_pending_) {
        //d/c/y + /? : 搜索目标确定后, 用 forced_target 执行原来的 operator.
        const ActionKind kind = operator_search_kind_;
        const Motion motion = operator_search_motion_;
        const std::size_t count = operator_search_count_;
        const bool has_count = operator_search_has_count_;
        const std::optional<char> reg = operator_search_register_;
        operator_search_pending_ = false;
        operator_search_register_.reset();

        const std::optional<Position> found =
            FindSearchTarget(last_search_, backward, count);
        if (!found.has_value()) {
            return;
        }
        ExecuteOperator(kind, motion, count, has_count, reg, found);
        return;
    }

    PerformSearch(last_search_, backward, 1);
}

std::optional<Position> Editor::FindSearchTarget(const std::string& query,
                                                 bool backward,
                                                 std::size_t count) const {
    if (query.empty()) {
        return std::nullopt;
    }

    // 收集所有行的所有字面匹配起点, 允许重叠.
    std::vector<Position> matches;
    for (std::size_t row = 0; row < buffer_.GetLineCount(); ++row) {
        const std::string& line = buffer_.GetLineAt(row);
        std::size_t pos = 0;
        while ((pos = line.find(query, pos)) != std::string::npos) {
            matches.push_back({row, pos});
            ++pos;
        }
    }

    if (matches.empty()) {
        return std::nullopt;
    }

    const std::size_t match_count = matches.size();
    const std::size_t offset = (count - 1) % match_count;

    if (!backward) {
        auto it = std::upper_bound(matches.begin(), matches.end(),
                                   window_.GetCursor());
        const std::size_t index =
            static_cast<std::size_t>(it - matches.begin());
        return matches[(index + offset) % match_count];
    }

    auto it = std::lower_bound(matches.begin(), matches.end(),
                               window_.GetCursor());
    const std::size_t index =
        static_cast<std::size_t>(it - matches.begin());
    return matches[(index + match_count - 1 - offset) % match_count];
}

void Editor::PerformSearch(const std::string& query, bool backward,
                           std::size_t count) {
    const std::optional<Position> target =
        FindSearchTarget(query, backward, count);
    if (!target.has_value()) {
        return;
    }
    window_.SetCursor(buffer_, *target, false);
}

void Editor::RepeatSearch(bool reverse, std::size_t count) {
    if (last_search_.empty()) {
        return;
    }
    const bool backward =
        reverse ? !last_search_backward_ : last_search_backward_;
    PerformSearch(last_search_, backward, count);
}

// ===================== Command-line 模式与文件操作 =====================

void Editor::HandleCommandLine(KeyEvent key) {
    //命令内容保存在command_中,不修改Buffer
    //Escape取消命令,Enter执行命令,Backspace/Delete删除末尾字符,可打印字符追加到末尾
    //注意空命令不能再删除字符
    if (key.code_ == KeyCode::Escape) {
        LeaveCommandLine();
    } else if (key.code_ == KeyCode::Enter) {
        ExecuteCommandLine();
    } else if (key.code_ == KeyCode::Backspace ||
               key.code_ == KeyCode::Delete) {
        if (!command_.empty()) {
            command_.pop_back();
        }
    } else if (key.code_ == KeyCode::Character) {
        if (IsPrintable(key.value_)) {
            command_ += key.value_;
        }
    }
}

void Editor::ExecuteCommandLine() {
    /*
    本批支持的命令:
        :w[rite][!] [file]
        :q[uit][!]
        :wq[!] [file]
        :e[dit][!] [file]
    其中 w/wr/wri/writ/write 等前缀都按 write 处理,
    q/qu/qui/quit 按 quit 处理, e/ed/edi/edit 按 edit 处理.
    wq 只接受完整的 "wq"/"wq!".

    具体行为举例:
      :w             保存到当前文件名; 如果当前是匿名 Buffer(没有文件名), 失败
      :w out.txt     写入 out.txt; 原本匿名时 out.txt 变成当前文件名,
                     原本已有文件名时当前文件名不变
      :q             当前没有未保存修改时退出
      :q             当前有未保存修改时失败, 不退出
      :q!            不管有没有修改, 强制退出
      :wq            先保存再退出; 保存失败时不退出
      :wq out.txt    先写入 out.txt, 成功再退出
      :e             重新加载当前文件; 有未保存修改时需要 :e!
      :e out.txt     切换到 out.txt; 有未保存修改时需要 :e!
      :e!            丢弃当前所有修改, 重新加载当前文件
      :e! out.txt    丢弃当前修改, 切换到 out.txt

    为什么要有 ! :
      没有 ! 时, 如果当前 Buffer 有未保存修改, :q/:e 会拒绝执行,
      防止用户不小心把改动丢掉. 加了 ! 就是明确表示"我知道, 丢就丢".
    */
    std::string cmd = Trim(command_);

    //先退出命令行模式. 注意它会把 command_ 清空,所以要先保存到 cmd.
    LeaveCommandLine();

    if (cmd.empty()) {
        return;
    }

    //拆出命令名和参数. 命令名和参数之间由一个或多个空格/Tab分隔.
    const std::size_t separator = cmd.find_first_of(" \t");
    std::string name = (separator == std::string::npos)
                           ? cmd
                           : cmd.substr(0, separator);
    std::string argument = (separator == std::string::npos)
                               ? std::string()
                               : Trim(cmd.substr(separator));

    //命令名末尾的 ! 是"强制执行"标记; 文件名里的 ! 不受影响.
    bool bang = false;
    if (!name.empty() && name.back() == '!') {
        bang = true;
        name.pop_back();
    }

    if (name.empty()) {
        message_ = "E492: Not an editor command";
        return;
    }

    // ---------- :set nu/nonu/rnu/nornu ----------
    if (name == "set") {
        if (argument == "nu" || argument == "number") {
            number_ = true;
        } else if (argument == "nonu" || argument == "nonumber") {
            number_ = false;
        } else if (argument == "rnu" ||
                   argument == "relativenumber") {
            relativenumber_ = true;
        } else if (argument == "nornu" ||
                   argument == "norelativenumber") {
            relativenumber_ = false;
        }
        return;
    }

    // ---------- :wq[!] [file] ----------
    if (name == "wq") {
        //wq 即使没有 ! 也会尝试保存并关闭窗口; 保存失败则保持运行.
        //保存到 argument(如果非空),否则保存到当前文件名.
        if (SaveBuffer(argument)) {
            running_ = false;
        }
        return;
    }

    // ---------- :w[rite][!] [file] ----------
    if (IsCommandPrefix(name, "write")) {
        if (argument.empty()) {
            //没有参数: 只能写入当前已有文件名; 匿名 Buffer 的 :w 失败.
            if (!buffer_.HasFileName()) {
                message_ = "E32: No file name";
                return;
            }
            SaveBuffer();
        } else {
            //:w file: 写入指定路径. 若当前 Buffer 原来没有文件名,
            //Buffer::SaveAs 会把 path 设成新的当前文件名; 否则保持不变.
            SaveBuffer(argument);
        }
        return;
    }

    // ---------- :q[uit][!] ----------
    if (IsCommandPrefix(name, "quit")) {
        //q 不接受参数. 带参数的 :q 视为非法指令, 不执行.
        if (!argument.empty()) {
            message_ = "E492: Not an editor command: " + name;
            return;
        }

        //没有 ! 时, 有未保存修改则拒绝退出.
        if (!bang && buffer_.IsModified()) {
            message_ = "E37: No write since last change (add ! to override)";
            return;
        }

        //q! 强制退出; q 且未修改也可以退出.
        running_ = false;
        return;
    }

    // ---------- :e[dit][!] [file] ----------
    if (IsCommandPrefix(name, "edit")) {
        std::filesystem::path target;

        if (argument.empty()) {
            //:e / :e! 重新编辑当前文件; 匿名 Buffer 没有当前文件, 失败.
            if (!buffer_.HasFileName()) {
                message_ = "E32: No file name";
                return;
            }
            target = buffer_.GetPath();
        } else {
            //:e file / :e! file 编辑指定文件.
            target = argument;
        }

        //没有 ! 时, 如果当前 Buffer 已修改, 必须拒绝,
        //否则会丢失用户尚未保存的内容. 有 ! 则强制丢弃修改.
        if (!bang && buffer_.IsModified()) {
            message_ = "E37: No write since last change (add ! to override)";
            return;
        }

        //加载目标文件. 成功后 Buffer 和 Window 都已重置.
        if (LoadBuffer(target)) {
            undo_stack_.clear();
            redo_stack_.clear();
            line_undo_.clear();
            have_pending_snapshot_ = false;
            message_ = "\"" + buffer_.GetDisplayName() + "\" loaded";
        }
        return;
    }

    //未识别的命令:不执行任何操作,仅显示提示.
    message_ = "E492: Not an editor command: " + name;
}

void Editor::LeaveCommandLine() {
    //恢复Normal模式并清空正在输入的命令
    mode_ = Mode::Normal;
    command_.clear();
}


bool Editor::SaveBuffer(const std::filesystem::path& path) {
    //1. path为空时调用Save,否则调用SaveAs
    //2. 捕获保存时的异常,把错误写入message_并返回false
    //3. 成功后生成包含文件名和行数的提示,返回true,供wq判断是否可以退出
    //
    //例子:
    //  :wq  -> path为空, 调用 buffer_.Save()
    //  :wq out.txt -> path="out.txt", 调用 buffer_.SaveAs("out.txt")
    //  如果 out.txt 所在目录不存在或没有写权限, 底层会抛异常,
    //  这里捕获异常, 返回 false, 这样 :wq 就不会退出编辑器.
    try {
        if (path.empty()) {
            //没有当前文件名时,:w 无法保存,必须让失败返回 false.
            if (!buffer_.HasFileName()) {
                message_ = "E32: No file name";
                return false;
            }
            buffer_.Save();
        } else {
            buffer_.SaveAs(path);
        }

        const std::string written_name =
            path.empty() ? buffer_.GetDisplayName() : path.filename().string();

        message_ = "\"" + written_name + "\" " +
                   std::to_string(buffer_.GetLineCount()) + "L written";
        return true;
    } catch (const std::exception& error) {
        message_ = std::string("E212: Cannot write: ") + error.what();
        return false;
    }
}

bool Editor::LoadBuffer(const std::filesystem::path& path) {
    //用 path 重新构造一个 Buffer, 然后整体替换当前内容.
    //如果构造过程抛异常, 原 Buffer 保持不变.
    try {
        Buffer loaded(path);
        buffer_ = std::move(loaded);

        //新文件的视口和光标都从头开始.
        //Window 默认构造后 rows_/columns_ 是最小值,
        //下一次 RefreshScreen 会再调用 Resize 适配终端.
        window_ = Window{};
        return true;
    } catch (const std::exception& error) {
        message_ = std::string("E484: Can't open file: ") + error.what();
        return false;
    }
}

void Editor::JumpMark(char name){
    Position target;
    if(!buffer_.GetMark(name,target)) return;
    if(target.row_ >= buffer_.GetLineCount()) return;
    const std::string& line = buffer_.GetLineAt(target.row_);
    //标记保存的是 Buffer 列号, 行内字符可能已经被增删.
    //跳转时把列限制到当前行的合法范围.
    if (line.empty()) {
        target.column_ = 0;
    } else if (target.column_ >= line.size()) {
        target.column_ = line.size() - 1;
    }
    window_.SetCursor(buffer_, target, false);
}

} // namespace sjtu
