#include "Editor.hpp"

#include <algorithm>
#include <cctype>
#include <exception>
#include <string>
#include <utility>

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
    st.message_ = message_;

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

    if (mode_ == Mode::CommandLine) {
        HandleCommandLine(key);
        return;
    }
    if (mode_ == Mode::Insert) {
        HandleInsert(key);
        return;
    }

    //Normal 模式下,每次按键都清除上一次的提示信息.
    //例如上次 :q 失败提示"有修改",按下一个键后提示消失.
    message_.clear();
    Execute(normal_parser_.Feed(key));
}

void Editor::Execute(const EditorAction& action) {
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
        //进入InsertMode,Editor自己就有对应方法
        EnterInsert(window_.GetCursor());
        return;

    case ActionKind::InsertAfter: {
        //从当前Char之后进入InsertMode
        //特判:如果Buffer表示当前Cursor所在的行是空的怎么办?
        Position pos = window_.GetCursor();
        std::string line = buffer_.GetLineAt(pos.row_);

        //非空行且尚未在行尾: 右移一格到"当前字符之后"的插入位置.
        //空行、或已经在行尾时,保持0/行尾位置.
        if (!line.empty() && pos.column_ < line.size()) {
            ++pos.column_;
        }
        EnterInsert(pos);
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
        DeleteCharacter(action.count_);
        return;

    case ActionKind::DeleteCharBefore:
        DeleteCharacterBefore(action.count_);
        return;

    case ActionKind::ToggleCase:
        ToggleCase(action.count_);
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

void Editor::EnterInsert(Position position) {
    //切换到Insert模式,设置插入位置并清除旧提示;允许光标停在行尾字符之后
    mode_ = Mode::Insert;
    window_.SetCursor(buffer_, position, true);
    message_.clear();
}

void Editor::LeaveInsert() {
    //从插入位置回到Normal模式的字符位置:不在行首时先左移一列,再限制光标范围
    Position pos = window_.GetCursor();
    if (pos.column_ > 0) {
        --pos.column_;
    }
    mode_ = Mode::Normal;
    window_.SetCursor(buffer_, pos, false);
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

void Editor::DeleteCharacter(std::size_t count) {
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
    unnamed_register_.text = line.substr(pos.column_, deleted);
    unnamed_register_.linewise = false;

    line.erase(pos.column_, deleted);
    buffer_.SetLine(pos.row_, std::move(line));

    //SetCursor 会在删除到行尾/清空行时自动把列钳到合法位置.
    window_.SetCursor(buffer_, {pos.row_, pos.column_}, false);
}

void Editor::DeleteCharacterBefore(std::size_t count) {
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
    unnamed_register_.text = line.substr(start, deleted);
    unnamed_register_.linewise = false;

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

} // namespace sjtu
