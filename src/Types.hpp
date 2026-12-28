/*
Types.hpp
这里放各模块共用的简单类型
注意字符下标和显示列不是一回事,一个Tab在Buffer中只有一个字符,在屏幕上可能占多列.
*/
#ifndef MINIVIM_TYPES_HPP
#define MINIVIM_TYPES_HPP

#include <cstddef>

namespace sjtu {

struct Position {
    //Buffer中的行号和字符下标;插入模式的column_可以等于该行长度
    size_t row_{0};
    size_t column_{0};

    //按"先比较行,再比较列"的字典序比较两个位置.
    //Advanced 中搜索单词位置、查找单词位置都会用到二分查找,
    //std::upper_bound / std::lower_bound 需要这个小于号.
    bool operator<(const Position& other) const noexcept {
        if (row_ != other.row_) return row_ < other.row_;
        return column_ < other.column_;
    }
};

struct ScreenSize {
    //终端的总行数和总列数,包括底部用于显示命令或提示的那一行
    size_t rows_{0};
    size_t columns_{0};
};

struct Viewport {
    //top_是顶部可见的Buffer行号,left_是左侧可见的显示列
    //rows_和columns_是正文区域的高度和宽度,不包含底部提示行
    size_t top_{0};
    size_t left_{0};
    size_t rows_{1};
    size_t columns_{1};
};

//分别表示普通模式、插入模式、命令行模式和搜索输入模式
enum class Mode {
    Normal,
    Insert,
    CommandLine,
    Search,
    Visual,
};

//Normal模式里所有"只改变光标/视口、不直接修改文本"的移动.
//Basic 只有四个方向;Advanced 第一批新增:
//  行内: 0(LineStart), $(LineEnd), ^(FirstNonBlank)
//  文件: gg(FileStart), G(FileEnd)
//  单词: w/e/b/ge, W/E/B/gE
//以后做 d/c/y 时,这些 Motion 仍然可以直接复用,只需要额外计算范围.
enum class Motion {
    Left,
    Down,
    Up,
    Right,
    LineStart,          // 0: 行首,包括行首空格
    LineEnd,            // $: 行尾
    FirstNonBlank,      // ^: 行内第一个非空格字符(课程规定 Tab 不算空白)
    FileStart,          // gg: 第一行或 [count] 指定的行
    FileEnd,            // G: 最后一行或 [count] 指定的行
    WordForward,        // w
    WordEnd,            // e
    WordBackward,       // b
    WordEndBackward,    // ge
    BigWordForward,     // W
    BigWordEnd,         // E
    BigWordBackward,    // B
    BigWordEndBackward, // gE
    Percent,            // %: 括号匹配, 或 [count]% 按百分比跳行
    SearchForward,      // operator 后的 /: 输入搜索串后作为 motion
    SearchBackward,     // operator 后的 ?: 输入搜索串后作为 motion
    SearchNext,         // operator 后的 n
    SearchPrevious,     // operator 后的 N
    TextObject          // operator 后的 i/a + 对象字符
};

} // namespace sjtu

#endif // MINIVIM_TYPES_HPP
