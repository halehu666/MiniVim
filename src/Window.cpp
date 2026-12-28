#include "Window.hpp"
#include "TextLayout.hpp"

#include <algorithm>
#include <cstddef>
#include <limits>
#include <string>
#include <vector>

namespace sjtu {

namespace {

//curswant 的"极大值"哨兵.
//$ 会把 desired_column_ 设成它, 之后按 j/k 时无论目标行多长都会停在行尾.
constexpr std::size_t EndOfLineWant = std::numeric_limits<std::size_t>::max();

//课程中 word 的空白分隔只有空格和换行(行内就是空格).
//Tab 不参与 word 划分是课程明确说明的,这里把它也当分隔符以避免把 Tab 当成单词字符.
bool IsBlank(char value) {
    return value == ' ' || value == '\t';
}

//普通 word 字符: 英文字母、数字、下划线.
//其他连续的非空白字符(如标点)会被当作另一类 word.
bool IsWordCharacter(char value) {
    return (value >= 'a' && value <= 'z') ||
           (value >= 'A' && value <= 'Z') ||
           (value >= '0' && value <= '9') ||
           value == '_';
}

//返回一行中第一个非空白字符的列.
//skip_tab=false 用于 ^: 课程要求这里的空白只指空格,Tab 不算空白.
//skip_tab=true 用于 gg/G: 按 Vim 的通常行为跳过空格和 Tab.
//如果整行都是空白,停在最后一个字符;空行停在0.
std::size_t FirstNonBlankColumn(const std::string& line, bool skip_tab) {
    if (line.empty()) {
        return 0;
    }

    std::size_t i = 0;
    while (i < line.size() &&
           (line[i] == ' ' || (skip_tab && line[i] == '\t'))) {
        ++i;
    }

    //整行都是空白字符: 课程要求停在最后一个字符上.
    if (i == line.size()) {
        return line.size() - 1;
    }
    return i;
}

// ----- % 括号匹配用的字符判断 -----
bool IsBracket(char value) {
    switch (value) {
    case '(':
    case ')':
    case '[':
    case ']':
    case '{':
    case '}':
        return true;
    default:
        return false;
    }
}

bool IsOpeningBracket(char value) {
    return value == '(' || value == '[' || value == '{';
}

char PairedBracket(char value) {
    switch (value) {
    case '(': return ')';
    case ')': return '(';
    case '[': return ']';
    case ']': return '[';
    case '{': return '}';
    case '}': return '{';
    default: return value;
    }
}

// 标记一行中哪些括号真正参与匹配.
// 双引号内和反斜杠后的括号不算; 双引号状态每一行重新开始.
std::vector<bool> ActiveBracketMask(const std::string& line) {
    std::vector<bool> active(line.size(), false);
    bool in_quote = false;

    for (std::size_t i = 0; i < line.size(); ++i) {
        const char value = line[i];

        // 反斜杠转义下一个字符, 所以下一个字符既不是引号也不是括号.
        if (value == '\\') {
            ++i;
            continue;
        }

        if (value == '"') {
            in_quote = !in_quote;
            continue;
        }

        if (!in_quote && IsBracket(value)) {
            active[i] = true;
        }
    }

    return active;
}

//一个 Buffer 中所有 word 的起点和终点.
//starts: 普通 word 的起点,用于 w/b.
//ends:   普通 word 的终点,用于 ge.
//ends_for_e: 用于 e 的终点. 和 ends 的唯一区别是它不包含空行.
//课程规定 e 跳过空行, 而 w/b/ge 会把空行当作一个 word.
struct WordPositions {
    std::vector<Position> starts;
    std::vector<Position> ends;
    std::vector<Position> ends_for_e;
};

//扫描整个 Buffer 收集 word 边界.
//big_word=false: 普通 word; big_word=true: WORD(连续非空白字符).
//一个 word 不会跨行. 空行对 w/b/ge 是一个 word,其起点和终点都是 (row,0).
//只含空格/Tab 的行没有 word.
WordPositions CollectWordPositions(const Buffer& buffer, bool big_word) {
    WordPositions result;

    for (std::size_t row = 0; row < buffer.GetLineCount(); ++row) {
        const std::string& line = buffer.GetLineAt(row);

        //空行是一个特殊 word: 对 w/b/ge 可见, 对 e 不可见.
        if (line.empty()) {
            result.starts.push_back({row, 0});
            result.ends.push_back({row, 0});
            continue;
        }

        std::size_t i = 0;
        while (i < line.size()) {
            //跳过空白.
            if (IsBlank(line[i])) {
                ++i;
                continue;
            }

            //确定当前字符所属的 word 类别.
            //普通 word: 1=字母数字下划线, 2=其他连续非空白字符(标点等).
            //WORD: 所有非空白字符都属于同一类.
            const int word_class = big_word ? 1 : (IsWordCharacter(line[i]) ? 1 : 2);

            std::size_t j = i + 1;
            while (j < line.size() && !IsBlank(line[j])) {
                const int next_class =
                    big_word ? 1 : (IsWordCharacter(line[j]) ? 1 : 2);
                if (next_class != word_class) {
                    break;
                }
                ++j;
            }

            result.starts.push_back({row, i});
            result.ends.push_back({row, j - 1});
            result.ends_for_e.push_back({row, j - 1});

            i = j;
        }
    }

    return result;
}

//在一个已经按文本顺序排好序的位置表中, 取严格排在 current 后面的第 count 个位置.
//成功返回 true; 不存在返回 false.
bool FindNextPosition(const std::vector<Position>& positions,
                      const Position& current, std::size_t count,
                      Position& target) {
    const auto it = std::upper_bound(positions.begin(), positions.end(), current);
    const std::size_t index = static_cast<std::size_t>(it - positions.begin());
    if (count > positions.size() - index) {
        return false;
    }
    target = positions[index + count - 1];
    return true;
}

//在位置表中取严格排在 current 前面的第 count 个位置.
bool FindPreviousPosition(const std::vector<Position>& positions,
                          const Position& current, std::size_t count,
                          Position& target) {
    const auto it = std::lower_bound(positions.begin(), positions.end(), current);
    const std::size_t index = static_cast<std::size_t>(it - positions.begin());
    if (count > index) {
        return false;
    }
    target = positions[index - count];
    return true;
}

//文件最后一个字符的位置. 空行返回该行唯一的0列.
Position LastPosition(const Buffer& buffer) {
    const std::size_t row = buffer.GetLineCount() - 1;
    const std::string& line = buffer.GetLineAt(row);
    return {row, line.empty() ? 0 : line.size() - 1};
}

Position FirstPosition() {
    return {0, 0};
}

} // namespace

void Window::Resize(ScreenSize terminal_size) {
    //底部留一行给命令或提示,其余作为正文区域;正文行数和列数都至少取1
    //修改视口即可
    if (terminal_size.rows_ > 1) {
        viewport_.rows_ = terminal_size.rows_ - 1;
    } else {
        viewport_.rows_ = 1;
    }

    if (terminal_size.columns_ > 0) {
        viewport_.columns_ = terminal_size.columns_;
    } else {
        viewport_.columns_ = 1;
    }
}

void Window::ApplyMotion(const Buffer& buffer, Motion motion,
                         std::size_t count, bool has_count) {
    /*
    这里是光标移动的总入口.

    curswant 可以先理解成"我想去的列":
      第1行: abcdef
      第2行: ab
      第3行: abcdef
    假设光标原本在第1行的 'd' 上(第4列, 从0开始数到3),
    按 j 到第2行时, 第2行太短, 光标只能停在 'b' 上;
    但编辑器心里仍然记着"我想去第4列".
    再按 j 到第3行时, 第3行够长, 光标就会回到 'd' 上.

    注意一个原则:
    - 普通移动成功: 光标按规则移动, 并更新 curswant;
    - 完全无法移动(如第一行按 k): 光标和 curswant 都不应无故变化;
    - 垂直移动 j/k: 使用并保留 desired_column_, 不覆盖它;
    - 水平移动 h/l: 真正移动了才更新 desired_column_;
    - $ 会把 curswant 设成一个"无限大"的值, 以后上下移动都会尽量到行尾.
    */

    switch (motion) {
    // ---------- 上下左右 ----------
    case Motion::Left:
        MoveLeft(buffer, count);
        return;
    case Motion::Right:
        MoveRight(buffer, count);
        return;
    case Motion::Up:
        MoveUp(buffer, count);
        return;
    case Motion::Down:
        MoveDown(buffer, count);
        return;

    // ---------- 0: 行首 ----------
    case Motion::LineStart: {
        //0 不接受 count; 即使已经在第0列, 也把 curswant 更新为第0列.
        SetCursor(buffer, {cursor_.row_, 0}, false);
        return;
    }

    // ---------- $: 行尾 ----------
    case Motion::LineEnd: {
        const std::size_t line_count = buffer.GetLineCount();

        //课程边界: 已经在最后一行且 count>1 时, 这次 [count]$ 失败.
        //但 curswant 仍然要设成行尾哨兵.
        if (cursor_.row_ == line_count - 1 && count > 1) {
            desired_column_ = EndOfLineWant;
            return;
        }

        //先向下移动 count-1 行(不超过最后一行), 再移动到目标行行尾.
        const std::size_t offset = count - 1;
        std::size_t target_row = cursor_.row_;
        if (offset > line_count - 1 - cursor_.row_) {
            target_row = line_count - 1;
        } else {
            target_row += offset;
        }

        const std::string& target_line = buffer.GetLineAt(target_row);
        cursor_.row_ = target_row;
        cursor_.column_ = target_line.empty() ? 0 : target_line.size() - 1;

        //$ 把 curswant 设成一个极大值, 表示"以后尽量到行尾".
        desired_column_ = EndOfLineWant;

        EnsureCursorVisible(buffer);
        return;
    }

    // ---------- ^: 当前行第一个非空白字符 ----------
    case Motion::FirstNonBlank: {
        const std::string& line = buffer.GetLineAt(cursor_.row_);
        //课程规定 ^ 的空白只包括空格, 不包括 Tab.
        const std::size_t column = FirstNonBlankColumn(line, false);
        SetCursor(buffer, {cursor_.row_, column}, false);
        //SetCursor 会把 curswant 更新到实际落点.
        return;
    }

    // ---------- gg: 第一行或 [count] 指定的行 ----------
    case Motion::FileStart: {
        const std::size_t line_count = buffer.GetLineCount();
        std::size_t target_row = 0;
        if (has_count) {
            //count 是行号,从1开始; 超过文件总行数时到末行.
            target_row = count - 1;
            if (target_row >= line_count) {
                target_row = line_count - 1;
            }
        }
        MoveToLine(buffer, target_row, true);
        return;
    }

    // ---------- G: 最后一行或 [count] 指定的行 ----------
    case Motion::FileEnd: {
        const std::size_t line_count = buffer.GetLineCount();
        std::size_t target_row = line_count - 1;

        if (has_count) {
            //G 和 1G 的差别: 无 count 到末行, 1G 到第一行.
            target_row = count - 1;
            if (target_row >= line_count) {
                target_row = line_count - 1;
            }
        }
        MoveToLine(buffer, target_row, true);
        return;
    }

    // ---------- 单词移动 ----------
    case Motion::WordForward:
    case Motion::WordEnd:
    case Motion::WordBackward:
    case Motion::WordEndBackward:
    case Motion::BigWordForward:
    case Motion::BigWordEnd:
    case Motion::BigWordBackward:
    case Motion::BigWordEndBackward:
        MoveWord(buffer, motion, count);
        return;

    // ---------- %: 括号匹配或按百分比跳转 ----------
    case Motion::Percent:
        TryPercent(buffer, count, has_count);
        return;
    }
}

bool Window::TryPercent(const Buffer& buffer, std::size_t count, bool has_count) {
    // ===== 有 count: 按百分比跳到第 ceil(count * N / 100) 行 =====
    if (has_count) {
        if (count < 1 || count > 100) {
            return false;
        }

        const std::size_t line_count = buffer.GetLineCount();
        if (line_count == 0) {
            return false;
        }

        // 先拆成 N = 100 * q + r, 避免 count * N 直接溢出.
        // ceil(count * N / 100) = count * q + ceil(count * r / 100).
        const std::size_t quotient = line_count / 100;
        const std::size_t remainder = line_count % 100;
        const std::size_t target_line =
            count * quotient + (count * remainder + 99) / 100;

        if (target_line == 0 || target_line > line_count) {
            return false;
        }

        // 列位置与 G 相同: 第一个非空白; 全空白停最后一个字符.
        MoveToLine(buffer, target_line - 1, true);
        return true;
    }

    // ===== 无 count: 括号匹配 =====
    const std::string& line = buffer.GetLineAt(cursor_.row_);
    const std::size_t begin = std::min(cursor_.column_, line.size());

    // 当前行从光标开始向右找第一个括号, 包含光标所在字符.
    std::size_t candidate = std::string::npos;
    for (std::size_t i = begin; i < line.size(); ++i) {
        if (IsBracket(line[i])) {
            candidate = i;
            break;
        }
    }
    if (candidate == std::string::npos) {
        return false;
    }

    // 候选括号如果在引号内或被反斜杠转义, 直接失败, 不继续找下一个.
    const std::vector<bool> start_active = ActiveBracketMask(line);
    if (!start_active[candidate]) {
        return false;
    }

    const char start_value = line[candidate];
    const bool forward = IsOpeningBracket(start_value);
    const char open_value = forward ? start_value : PairedBracket(start_value);
    const char close_value = forward ? PairedBracket(start_value) : start_value;

    Position target;
    bool found = false;
    std::size_t depth = 1;

    if (forward) {
        // 从候选括号后面继续向后找同种括号.
        for (std::size_t row = cursor_.row_;
             row < buffer.GetLineCount() && !found; ++row) {
            const std::string& current = buffer.GetLineAt(row);
            const std::vector<bool> active = ActiveBracketMask(current);
            const std::size_t first =
                (row == cursor_.row_) ? candidate + 1 : 0;

            for (std::size_t column = first; column < current.size(); ++column) {
                if (!active[column]) {
                    continue;
                }

                const char value = current[column];
                if (value == open_value) {
                    ++depth;
                } else if (value == close_value) {
                    --depth;
                    if (depth == 0) {
                        target = {row, column};
                        found = true;
                        break;
                    }
                }
            }
        }
    } else {
        // 候选是右括号: 从它前面向前找同种左括号.
        for (std::size_t row = cursor_.row_ + 1; row > 0 && !found;) {
            --row;
            const std::string& current = buffer.GetLineAt(row);
            const std::vector<bool> active = ActiveBracketMask(current);
            const std::size_t first =
                (row == cursor_.row_) ? candidate : current.size();

            for (std::size_t column = first; column > 0;) {
                --column;
                if (!active[column]) {
                    continue;
                }

                const char value = current[column];
                if (value == close_value) {
                    ++depth;
                } else if (value == open_value) {
                    --depth;
                    if (depth == 0) {
                        target = {row, column};
                        found = true;
                        break;
                    }
                }
            }
        }
    }

    if (!found) {
        return false;
    }

    SetCursor(buffer, target, false);
    return true;
}

void Window::EnsureCursorVisible(const Buffer& buffer) {
    //1. 光标高于或低于可见区域时,调整top_,使光标刚好进入区域
    //2. 把光标的字符下标换算成显示列,再用相同思路调整left_
    if (cursor_.row_ < viewport_.top_) {
        viewport_.top_ = cursor_.row_;
    } else if (viewport_.top_ + viewport_.rows_ <= cursor_.row_) {
        viewport_.top_ = cursor_.row_ - viewport_.rows_ + 1;
    }

    const std::string& line = buffer.GetLineAt(cursor_.row_);
    const std::size_t column = std::min(cursor_.column_, line.size());
    const std::size_t render_column = BufferColumnToRenderColumn(line, column);

    if (render_column < viewport_.left_) {
        viewport_.left_ = render_column;
    } else if (render_column >= viewport_.left_ + viewport_.columns_) {
        viewport_.left_ = render_column - viewport_.columns_ + 1;
    }
}

const Position& Window::GetCursor() const {
    //返回当前光标位置的只读引用
    return cursor_;
}

const Viewport& Window::GetViewport() const {
    //返回当前可见区域的只读引用,供Renderer绘制
    return viewport_;
}


void Window::SetCursor(const Buffer& buffer, Position position, bool allow_line_end) {
    /*
    把光标设置到调用者给出的位置, 并负责:
    1. 把行号限制在合法范围;
    2. 根据 allow_line_end 限制列号;
    3. 用最终落点更新 curswant(desired_column_);
    4. 调整视口保证光标可见.

    allow_line_end=true : Insert 模式, 列可以等于行长;
    allow_line_end=false: Normal 模式, 只能停在真实字符上.
    */
    const std::size_t line_count = buffer.GetLineCount();
    if (line_count == 0) {
        //Buffer 正常情况下至少有一行; 这里只做防御.
        cursor_ = {0, 0};
        desired_column_ = 0;
        return;
    }

    if (position.row_ >= line_count) {
        position.row_ = line_count - 1;
    }

    const std::string& line = buffer.GetLineAt(position.row_);
    std::size_t max_column = 0;
    if (allow_line_end) {
        //插入位置可以是行尾,即 column == line.size().
        max_column = line.size();
    } else if (!line.empty()) {
        //普通模式必须落在实际字符上.
        max_column = line.size() - 1;
    }
    //空行在两种模式下都只有 column=0.

    if (position.column_ > max_column) {
        position.column_ = max_column;
    }

    cursor_ = position;

    //curswant 按实际落点的显示列更新. 注意这里换算的是显示列,
    //因此 Tab 占多列时也会得到正确结果.
    desired_column_ = BufferColumnToRenderColumn(line, cursor_.column_);

    EnsureCursorVisible(buffer);
}


void Window::MoveLeft(const Buffer& buffer, std::size_t count) {
    //向左移动count个字符,最多到行首.
    //只有在真的发生移动时才把 curswant 设为实际落点;
    //已经在行首或空行时,保留原来的 desired_column_.
    //
    //例子: 当前行 "abcdef", 光标在 'd'(第4列, 下标3)
    //  h     -> 光标到 'c'(下标2)
    //  2h    -> 光标到 'b'(下标1)
    //  99h   -> 最多到行首 'a'(下标0)
    //  已经在 'a' 时按 h -> 完全不动, curswant 也不改
    //  空行按 h -> 完全不动
    const std::string& line = buffer.GetLineAt(cursor_.row_);
    const std::size_t distance = std::min(count, cursor_.column_);
    if (distance == 0) {
        return;
    }

    cursor_.column_ -= distance;
    desired_column_ = BufferColumnToRenderColumn(line, cursor_.column_);
    EnsureCursorVisible(buffer);
}

void Window::MoveRight(const Buffer& buffer, std::size_t count) {
    //向右移动count个字符,最多到最后一个字符,不跨行.
    //没有实际移动时保留 curswant.
    //
    //例子: 当前行 "abc", 光标在 'a'(下标0)
    //  l   -> 'b'
    //  2l  -> 'c'
    //  99l -> 最多停在 'c', 不会跳到下一行
    //  已经在 'c' 时按 l -> 完全不动, curswant 也不改
    const std::string& line = buffer.GetLineAt(cursor_.row_);
    const std::size_t last_column = line.empty() ? 0 : line.size() - 1;
    if (cursor_.column_ >= last_column) {
        return;
    }

    const std::size_t distance =
        std::min(count, last_column - cursor_.column_);
    if (distance == 0) {
        return;
    }

    cursor_.column_ += distance;
    desired_column_ = BufferColumnToRenderColumn(line, cursor_.column_);
    EnsureCursorVisible(buffer);
}


void Window::MoveUp(const Buffer& buffer, std::size_t count) {
    //已经在第一行时完全不动, curswant 也不改.
    //
    //例子: 有3行, 光标在第3行的第4列, 当前希望列(curswant)也是4
    //  k   -> 到第2行, 尽量停在第4列
    //  2k  -> 到第1行; 如果第1行太短, 实际列会被截到行尾,
    //         但 curswant 仍是4, 以后向下移动到长行还能回到第4列
    //  99k -> 最多到第1行
    //  已经在第1行时按 k -> 完全不动
    if (cursor_.row_ == 0) {
        return;
    }

    //先算目标行,最多到第一行.
    std::size_t target_row = 0;
    if (cursor_.row_ > count) {
        target_row = cursor_.row_ - count;
    }

    //按希望保持的显示列(curswant)换算成目标行的字符下标.
    //RenderColumnToBufferColumn 可能返回 line.size()(例如字符串最大哨兵),
    //而 Normal 模式必须落在最后一个字符上, 所以需要钳制.
    const std::string& target_line = buffer.GetLineAt(target_row);
    std::size_t target_column =
        RenderColumnToBufferColumn(target_line, desired_column_);
    if (!target_line.empty() && target_column >= target_line.size()) {
        target_column = target_line.size() - 1;
    } else if (target_line.empty()) {
        target_column = 0;
    }

    cursor_.row_ = target_row;
    cursor_.column_ = target_column;

    //注意: 这里不修改 desired_column_.
    //即使目标行比 curswant 短, 以后移动到长行时仍会回到原期望列.
    EnsureCursorVisible(buffer);
}

void Window::MoveDown(const Buffer& buffer, std::size_t count) {
    //已经在最后一行时完全不动, curswant 也不改.
    const std::size_t line_count = buffer.GetLineCount();
    if (cursor_.row_ + 1 >= line_count) {
        return;
    }

    //先算目标行,最多到最后一行.
    std::size_t target_row = line_count - 1;
    if (count <= line_count - 1 - cursor_.row_) {
        target_row = cursor_.row_ + count;
    }

    const std::string& target_line = buffer.GetLineAt(target_row);
    std::size_t target_column =
        RenderColumnToBufferColumn(target_line, desired_column_);
    if (!target_line.empty() && target_column >= target_line.size()) {
        target_column = target_line.size() - 1;
    } else if (target_line.empty()) {
        target_column = 0;
    }

    cursor_.row_ = target_row;
    cursor_.column_ = target_column;

    //垂直移动不改变 curswant.
    EnsureCursorVisible(buffer);
}

void Window::MoveToLine(const Buffer& buffer, std::size_t row, bool skip_tab) {
    //把光标移动到指定行,并停在第一个非空白字符上.
    //如果整行都是空白,FirstNonBlankColumn 会返回最后一个字符.
    const std::size_t line_count = buffer.GetLineCount();
    if (row >= line_count) {
        row = line_count - 1;
    }

    const std::string& line = buffer.GetLineAt(row);
    const std::size_t column = FirstNonBlankColumn(line, skip_tab);

    //SetCursor 会把 curswant 更新为实际落点的显示列.
    //即使目标行就是当前行, 也会按规则重新定位(例如 G 在当前行也要到第一个非空白).
    SetCursor(buffer, {row, column}, false);
}

void Window::MoveWord(const Buffer& buffer, Motion motion, std::size_t count) {
    /*
    单词移动统一用"先收集所有边界, 再按顺序取第 count 个"的方式实现.

    对普通 word 来说:
      "foo bar" 里有词 foo 和 bar.
      光标在 f 上:
        w   -> bar 的 b
        2w  -> 因为后面没有更多词, 按课程规则到本行最后一个字符 r
        e   -> foo 的最后一个字符 o
        b   -> 没有上一个词, 到文件第一行第一个字符 f
      "foo-bar.baz" 里, foo、-、bar、.、baz 分别算不同的 word;
      但是 W/E/B/gE 按 WORD 划分, 整个 "foo-bar.baz" 算一个 WORD,
      因为 WORD 只把空格和换行当作分隔.

    对空行:
      w/b/ge 会把空行当作一个词并停下来;
      e 会跳过空行, 继续找下一个真正的词.

    这样做的原因:
    1. w/e 向后移动; b/ge 向前移动;
    2. count 的语义相当于连续执行 count 次;
    3. 用 std::upper_bound/lower_bound 可以直接跳过大量位置,
       即使 count 很大也不需要真的循环 count 次.

    各个命令使用的边界表:
        w / W : 下一个 word 起点
        e / E : 下一个 word 终点(跳过空行)
        b / B : 上一个 word 起点
        ge/gE : 上一个 word 终点
    */
    const bool big_word =
        motion == Motion::BigWordForward ||
        motion == Motion::BigWordEnd ||
        motion == Motion::BigWordBackward ||
        motion == Motion::BigWordEndBackward;

    const WordPositions positions = CollectWordPositions(buffer, big_word);

    Position target;
    bool found = false;

    switch (motion) {
    case Motion::WordForward:
    case Motion::BigWordForward:
        //没有下一个 word 起点时, 按课程要求到文件最后一行最后一个字符.
        found = FindNextPosition(positions.starts, cursor_, count, target);
        if (!found) {
            target = LastPosition(buffer);
        }
        break;

    case Motion::WordEnd:
    case Motion::BigWordEnd:
        //没有下一个 word 终点时, 同样到文件最后一行最后一个字符.
        //e 使用 ends_for_e, 所以会跳过空行.
        found = FindNextPosition(positions.ends_for_e, cursor_, count, target);
        if (!found) {
            target = LastPosition(buffer);
        }
        break;

    case Motion::WordBackward:
    case Motion::BigWordBackward:
        //没有上一个 word 起点时, 到文件第一行第一个字符.
        found = FindPreviousPosition(positions.starts, cursor_, count, target);
        if (!found) {
            target = FirstPosition();
        }
        break;

    case Motion::WordEndBackward:
    case Motion::BigWordEndBackward:
        //ge/gE 使用包含空行的 ends 表, 所以会把空行当作一个 word 终点.
        found = FindPreviousPosition(positions.ends, cursor_, count, target);
        if (!found) {
            target = FirstPosition();
        }
        break;

    default:
        return;
    }

    //单词移动完成后, curswant 更新为终点的显示列.
    SetCursor(buffer, target, false);
}

bool Window::HasNextWordStart(const Buffer& buffer, Motion motion,
                              std::size_t count) const {
    const bool big_word = (motion == Motion::BigWordForward);
    const WordPositions positions = CollectWordPositions(buffer, big_word);
    Position ignored;
    return FindNextPosition(positions.starts, cursor_, count, ignored);
}

// ===== zt / zz / zb: 只调整视口顶部,不移动光标 =====

void Window::ScrollTop() {
    //当前行对齐正文顶部.
    viewport_.top_ = cursor_.row_;
}

void Window::ScrollCenter() {
    //当前行对齐正文中间.
    //偶数高度时使用靠上的中间行, 所以偏移是 (H-1)/2.
    const std::size_t height = std::max<std::size_t>(viewport_.rows_, 1);
    const std::size_t offset = (height - 1) / 2;
    viewport_.top_ = (cursor_.row_ > offset) ? (cursor_.row_ - offset) : 0;
}

void Window::ScrollBottom() {
    //当前行对齐正文底部.
    const std::size_t height = std::max<std::size_t>(viewport_.rows_, 1);
    const std::size_t offset = height - 1;
    viewport_.top_ = (cursor_.row_ > offset) ? (cursor_.row_ - offset) : 0;
}

void Window::KeepCursorInView(const Buffer& buffer){
    const size_t h = buffer.GetLineCount();
    if(h == 0) return;
    std::size_t first_visible = viewport_.top_;
    std::size_t last_visible = std::min(viewport_.top_ + viewport_.rows_ - 1,h - 1);
    std::size_t target_row = cursor_.row_;
    if(target_row < first_visible) target_row = first_visible;
    if(target_row > last_visible) target_row = last_visible;
    if(target_row == cursor_.row_) return;
     // 光标需要被拉回可见范围. 用 curswant 计算目标行的列.
    const std::string& target_line = buffer.GetLineAt(target_row);
    std::size_t target_column =
        RenderColumnToBufferColumn(target_line, desired_column_);
    // Normal 模式规定光标必须停在真实字符上.
    // 空行只有0列合法; 非空行最大列是长度-1.
    if (target_line.empty()) {
        target_column = 0;
    } else if (target_column >= target_line.size()) {
        target_column = target_line.size() - 1;
    }
    // 只修改光标位置, 不修改 desired_column_.
    cursor_.row_ = target_row;
    cursor_.column_ = target_column;
    // 目标行已经在可见范围内, 所以这里不会再改变 top_.
    // 它主要用于保证横向视口也能让新光标位置可见.
    EnsureCursorVisible(buffer); 
}

void Window::ScrollViewDown(const Buffer& buffer, std::size_t count) {
    const std::size_t line_count = buffer.GetLineCount();
    if (line_count == 0) {
        return;
    }

    const std::size_t max_top = line_count - 1;
    if (count > max_top - viewport_.top_) {
        viewport_.top_ = max_top;
    } else {
        viewport_.top_ += count;
    }
    KeepCursorInView(buffer);
}

void Window::ScrollViewUp(const Buffer& buffer, std::size_t count) {
    if (count > viewport_.top_) {
        viewport_.top_ = 0;
    } else {
        viewport_.top_ -= count;
    }
    KeepCursorInView(buffer);
}

void Window::HalfPage(const Buffer& buffer, std::size_t step, bool down) {
    const std::size_t line_count = buffer.GetLineCount();
    if (line_count == 0 || step == 0) {
        return;
    }

    if (down) {
        viewport_.top_ = std::min(viewport_.top_ + step, line_count - 1);
        cursor_.row_ = std::min(cursor_.row_ + step, line_count - 1);
    } else {
        viewport_.top_ = viewport_.top_ > step ? viewport_.top_ - step : 0;
        cursor_.row_ = cursor_.row_ > step ? cursor_.row_ - step : 0;
    }

    //半屏滚动也保留 curswant: 新行的目标列由 desired_column_ 决定.
    const std::string& line = buffer.GetLineAt(cursor_.row_);
    std::size_t column =
        RenderColumnToBufferColumn(line, desired_column_);
    if (line.empty()) {
        column = 0;
    } else if (column >= line.size()) {
        column = line.size() - 1;
    }
    cursor_.column_ = column;
    KeepCursorInView(buffer);
}

}

// namespace sjtu
