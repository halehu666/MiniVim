/*
Window.hpp
Window保存光标位置和正文的可见区域,根据Buffer的行数和行长限制移动范围.
移动只改变光标和视口,文件内容的修改由Buffer完成.

Advanced 第一批改造:
1. ApplyMotion 增加 count 参数,并支持更多 Motion;
2. 增加 zt/zz/zb 三个滚动操作;
3. 保留 desired_column_ 作为 curswant 的实现基础.
*/
#ifndef MINIVIM_WINDOW_HPP
#define MINIVIM_WINDOW_HPP

#include "Buffer.hpp"
#include "Types.hpp"


namespace sjtu {

class Window {

public:
    void Resize(ScreenSize terminal_size);

    //执行一个移动命令.
    //count: 命令的重复次数/目标行号,由 Command 解析器给出,默认1.
    //has_count: 用户是否真的输入了数字前缀. 目前 G 和 % 需要区分:
    //    G(无count) -> 最后一行; [count]G -> 第count行.
    //    %(无count) -> 括号匹配; [count]% -> 按百分比跳行.
    void ApplyMotion(const Buffer& buffer, Motion motion,
                     std::size_t count = 1, bool has_count = false);

    // % 的单独入口. 返回 false 表示这次 % 失败:
    //   无 count: 当前行找不到括号, 或括号没有配对;
    //   有 count: count 不在 1..100, 或目标行不合法.
    // 失败时不会改动光标和视口.
    bool TryPercent(const Buffer& buffer, std::size_t count, bool has_count);

    void EnsureCursorVisible(const Buffer& buffer);

    //allow_line_end为true时允许停在最后一个字符之后,供插入模式使用
    void SetCursor(const Buffer& buffer, Position position, bool allow_line_end);
    const Position& GetCursor() const ;
    const Viewport& GetViewport() const ;

    // ===== 本批新增: 窗口滚动命令 zt / zz / zb =====
    //它们不修改 Buffer 内容和光标, 只改变 viewport_.top_.
    void ScrollTop();     // zt
    void ScrollCenter();  // zz
    void ScrollBottom();  // zb
    void ScrollViewDown(const Buffer& buffer,size_t count); //c-e
    void ScrollViewUp(const Buffer& buffer,size_t count); //c-y
    // <C-d> / <C-u>: 按 step 行做半屏滚动, 同时移动光标的行.
    void HalfPage(const Buffer& buffer, std::size_t step, bool down);

    //用于 d/c/y 里的 w/W 特例:
    //返回执行 [count]w 或 [count]W 后是否真的找到了下一个 word 起点.
    //如果没有找到(回退到文件最后字符), 操作符的范围需要扩展到行尾.
    bool HasNextWordStart(const Buffer& buffer, Motion motion, std::size_t count) const;

private:
    void MoveLeft(const Buffer& buffer, size_t count);
    void MoveRight(const Buffer& buffer, size_t count);
    void MoveUp(const Buffer& buffer, size_t count);
    void MoveDown(const Buffer& buffer, size_t count);

    //把光标移动到指定行,并按课程规则放到第一个非空白字符上.
    //skip_tab=true 时把 Tab 也视为空白,供 gg/G 使用;
    //^ 命令明确要求只跳过空格,不跳过 Tab,所以单独处理.
    //它只负责 G/gg 这类"整行定位"移动.
    void MoveToLine(const Buffer& buffer, size_t row, bool skip_tab);

    //处理 w/e/b/ge/W/E/B/gE.
    //big_word 表示按 WORD 规则划分(big_word=true),
    //否则按普通 word 规则划分.
    void MoveWord(const Buffer& buffer, Motion motion, size_t count);

    void KeepCursorInView(const Buffer& buffer);

    Position cursor_{}; //Buffer中的光标位置
    Viewport viewport_{}; //正文可见区域及其滚动偏移
    size_t desired_column_{0}; //上下移动时希望保持的显示列,经过短行时也保留这个目标
};

} // namespace sjtu

#endif // MINIVIM_WINDOW_HPP
