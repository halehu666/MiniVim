#include "Renderer.hpp"
#include "TextLayout.hpp"

#include <algorithm>
#include <vector>

namespace sjtu {

//我们在Render中保留了所有需要用到控制序列的部分逻辑,你不应该修改它们.
//啥是控制序列?它们是嵌入在文本流中的“指令”,告诉终端执行特定操作(比如移动光标、改变文字颜色、清屏或清除行内容).   
namespace {

void AppendClearedLine(std::string& frame, std::string_view contents, std::size_t width, bool newline) {
    //追加不超过width列的显示内容,再用ESC[K清除这一行余下的旧内容
    //需要换行时同时输出回车和换行,因为raw模式关闭了终端的自动输出转换
    //你在生成帧的时候生成每一行都应该调用这个函数
    frame.append(contents.substr(0, width));
    frame += "\x1b[K";
    if (newline) {
        frame += "\r\n";
    }
}

std::string CursorSequence(std::size_t row, std::size_t column) {
    //生成定位光标的ANSI转义序列,这里接收的行列都从1开始
    return "\x1b[" + std::to_string(row) + ';' + std::to_string(column) + 'H';
}

//返回某个可见行在 visual 选区中的字符区间.
bool GetVisualSelection(const Buffer& buffer, const Window& window,
                        const RenderState& state, std::size_t row,
                        std::size_t& start, std::size_t& end) {
    if (!state.visual_ || row >= buffer.GetLineCount()) {
        return false;
    }

    Position anchor = state.visual_anchor_;
    Position cursor = window.GetCursor();
    if (cursor.row_ < anchor.row_ ||
        (cursor.row_ == anchor.row_ && cursor.column_ < anchor.column_)) {
        std::swap(anchor, cursor);
    }
    if (row < anchor.row_ || row > cursor.row_) {
        return false;
    }

    const std::size_t line_size = buffer.GetLineAt(row).size();
    if (state.visual_linewise_) {
        start = 0;
        end = line_size;
        return true;
    }

    if (anchor.row_ == cursor.row_) {
        start = anchor.column_;
        end = cursor.column_;
    } else if (row == anchor.row_) {
        start = anchor.column_;
        end = line_size;
    } else if (row == cursor.row_) {
        start = 0;
        end = cursor.column_;
    } else {
        start = 0;
        end = line_size;
    }
    return true;
}

//生成一行带选区高亮的显示文本. 选区内容用反显(交换前景/背景)表示.
std::string VisualContent(std::string_view line, std::size_t left,
                          std::size_t max_width, bool has_selection,
                          std::size_t sel_start, std::size_t sel_end) {
    std::string expanded;
    std::vector<char> selected;
    std::size_t column = 0;

    for (std::size_t index = 0; index < line.size(); ++index) {
        const char value = line[index];
        const bool in_selection =
            has_selection && index >= sel_start && index <= sel_end;
        if (value == '\t') {
            const std::size_t next = NextScreenColumn(column, value);
            const std::size_t width = next - column;
            expanded.append(width, ' ');
            selected.insert(selected.end(), width, in_selection ? 1 : 0);
            column = next;
        } else {
            expanded.push_back(value);
            selected.push_back(in_selection ? 1 : 0);
            ++column;
        }
    }

    const bool newline_selected =
        has_selection && sel_start <= line.size() && line.size() <= sel_end;
    if (newline_selected) {
        expanded.push_back(' ');
        selected.push_back(1);
    }

    const std::size_t begin = std::min(left, expanded.size());
    const std::size_t finish =
        std::min(left + max_width, expanded.size());

    std::string result;
    bool active = false;
    for (std::size_t i = begin; i < finish; ++i) {
        const bool highlighted = selected[i] != 0;
        if (highlighted && !active) {
            result += "\x1b[7m";
            active = true;
        } else if (!highlighted && active) {
            result += "\x1b[27m";
            active = false;
        }
        result.push_back(expanded[i]);
    }
    if (active) {
        result += "\x1b[27m";
    }
    return result;
}

}

std::string Renderer::Render(const Buffer& buffer, const Window& window, const RenderState& state) const {
    //1. 隐藏光标并回到屏幕左上角,开始拼接新的一帧(一帧就是一个长string)
    //2. 按视口逐行取Buffer内容,展开Tab后再横向截取;超出文件的行显示~
    //3. 绘制底部一行,优先显示命令行,其次是提示信息,最后是Insert模式标记
    //4. 根据当前模式计算光标的屏幕位置,追加定位序列并重新显示光标
    //你应该区分我们的Cursor光标(它代表当前用户在修改文件的哪个位置)和终端显示的白色亮条,白色亮条在屏幕中的位置是由光标位置和视口位置计算的
    auto& viewport = window.GetViewport();
    auto width = std::max<std::size_t>(viewport.columns_, 1);

    //行号栏宽度: 至少 numberwidth=4, 并包含行号后的一个空格.
    std::size_t number_gutter = 0;
    if (state.number_ || state.relativenumber_) {
        std::size_t digits = 1;
        if (state.number_) {
            digits = std::max(digits, std::to_string(buffer.GetLineCount()).size());
        }
        if (state.relativenumber_) {
            digits = std::max(
                digits,
                std::to_string(std::max<std::size_t>(viewport.rows_, 1)).size());
        }
        number_gutter = std::max<std::size_t>(4, digits + 1);
    }

    std::string frame;
    frame.reserve((viewport.rows_ + 1) * (width + 8));
    frame += "\x1b[?25l";
    frame += "\x1b[H";

    const std::size_t body_width =
        width > number_gutter ? width - number_gutter : 0;

    for (std::size_t screen_row = 0; screen_row < viewport.rows_; ++screen_row) {
        size_t r = viewport.top_ + screen_row;
        std::string gutter;
        const bool fill = r >= buffer.GetLineCount();

        if (fill) {
            gutter.assign(number_gutter, ' ');
        } else if (number_gutter > 0) {
            const Position cursor = window.GetCursor();
            const bool is_cursor = r == cursor.row_;
            std::size_t value = 0;
            bool left_align = false;

            if (state.number_ && state.relativenumber_) {
                if (is_cursor) {
                    value = r + 1;
                    left_align = true;
                } else {
                    value = r > cursor.row_ ? r - cursor.row_
                                            : cursor.row_ - r;
                }
            } else if (state.number_) {
                value = r + 1;
            } else {
                value = is_cursor
                            ? 0
                            : (r > cursor.row_ ? r - cursor.row_
                                               : cursor.row_ - r);
            }

            std::string text = std::to_string(value);
            const std::size_t field = number_gutter - 1;
            if (text.size() < field) {
                if (left_align) {
                    text.append(field - text.size(), ' ');
                } else {
                    text.insert(0, field - text.size(), ' ');
                }
            }
            gutter = text;
            gutter.push_back(' ');
        }

        if (state.visual_) {
            std::string content;
            if (fill) {
                content = body_width > 0 ? "~" : "";
            } else {
                std::size_t sel_start = 0;
                std::size_t sel_end = 0;
                const bool has_selection =
                    GetVisualSelection(buffer, window, state, r, sel_start,
                                       sel_end);
                content = VisualContent(buffer.GetLineAt(r), viewport.left_,
                                        body_width, has_selection, sel_start,
                                        sel_end);
            }

            if (width <= number_gutter) {
                frame.append(gutter.substr(0, width));
                frame += "\x1b[K\r\n";
            } else {
                frame += gutter;
                frame += content;
                frame += "\x1b[K\r\n";
            }
            continue;
        }

        std::string content;
        if (fill) {
            content = "~";
        } else {
            content = ExpandForDisplay(buffer.GetLineAt(r));
            if (viewport.left_ < content.size()) {
                content = content.substr(viewport.left_, body_width);
            } else {
                content.clear();
            }
        }
        AppendClearedLine(frame, gutter + content, width, true);
    }

    std::string bottom;
    if (state.mode_ == Mode::CommandLine || state.mode_ == Mode::Search) {
        bottom = state.command_prefix_ + state.command_;
    } else if (!state.message_.empty()) {
        bottom = state.message_;
    } else if (state.mode_ == Mode::Insert) {
        bottom = "-- INSERT --";
    } else if (state.mode_ == Mode::Visual) {
        bottom = state.visual_linewise_ ? "-- VISUAL LINE --" : "-- VISUAL --";
    }
    AppendClearedLine(frame, bottom, width, false);
    //这里是提示3中的部分
    //我们只会在CommandMode的时候检查一下底部的命令内容,在NormalMode不会看底部,所以message你可以随意写

    std::size_t cursor_row{0};
    std::size_t cursor_column{0};
    if(state.mode_ == Mode::CommandLine || state.mode_ == Mode::Search){
        cursor_row = viewport.rows_ + 1;
        cursor_column = std::min(
            state.command_prefix_.size() + state.command_.size() + 1, width);
    }
    else{
        auto cursor = window.GetCursor();
        auto s = buffer.GetLineAt(cursor.row_);
        if(cursor.row_ >= viewport.top_)
        cursor_row = cursor.row_ - viewport.top_ + 1;
        else cursor_row = 1;
        std::size_t buffer_column = std::min(cursor.column_, s.size());
        std::size_t render_column =
            BufferColumnToRenderColumn(s, buffer_column);
        if (buffer_column < s.size() && s[buffer_column] == '\t') {
            //Tab 字符占据多列时, 光标显示在 Tab 的最后一列.
            render_column = NextScreenColumn(render_column, '\t') - 1;
        }
        int tmp = static_cast<int>(render_column);
        if(tmp >= viewport.left_)
        cursor_column = number_gutter + (tmp - viewport.left_) + 1;
        else cursor_column = number_gutter + 1;
    }
    //计算cursor_row和cursor_column即可    

    frame += CursorSequence(cursor_row, cursor_column);
    frame += "\x1b[?25h";
    return frame;
}

std::string Renderer::ExpandForDisplay(std::string_view line) {
    //从左到右扫描buffer中一整行的实际内容,并扩展到render应该输出的视图
    //你应该在Render中调用这个函数,并把函数返回的结果按照视口剪切用于Render的某些行
    std::string res = "";
    size_t col{0};
    for(char c : line){
        if(c == '\t'){
            int nxt = NextScreenColumn(col,c);
            res.append(nxt - col,' ');
            col = nxt;
        }
        else{
            res += c;
            col = NextScreenColumn(col,c);
        }
    }
    return res;
}
} // namespace sjtu
