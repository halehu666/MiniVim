#include "Command.hpp"

namespace sjtu {

namespace {

//课程规定的 count 上限.
constexpr std::size_t CountMax = 1000000;

//判断字符是不是可打印 ASCII(0x20~0x7E).
//r 命令用它可以判断等待到的字符是否合法.
bool IsPrintable(char value) {
    return value >= 0x20 && value < 0x7F;
}

//在当前 count 后面追加一个数字,并按照课程要求做饱和处理.
//例如当前 count=999999,再按一个 9,结果钳到 1000000.
//注意: 达到上限后仍然要继续消费后面的数字,不能让它们变成新命令,
//所以调用方在读到数字后总是返回"暂无动作",即使已经饱和.
std::size_t AppendCountDigit(std::size_t current, std::size_t digit) {
    //对应课程描述的检查: count > (COUNT_MAX - digit) / 10 时就会溢出.
    if (current > (CountMax - digit) / 10) {
        return CountMax;
    }
    const std::size_t next = current * 10 + digit;
    return next > CountMax ? CountMax : next;
}

//operator 前面的 count 和 motion 前面的 count 相乘, 并做上限饱和.
std::size_t MultiplyCount(std::size_t left, std::size_t right) {
    if (left > CountMax / right) {
        return CountMax;
    }
    return left * right;
}

} // namespace

EditorAction NormalModeParser::MakeExplicitAction(ActionKind kind,
                                                   std::optional<Motion> motion,
                                                   std::size_t count,
                                                   bool has_count) {
    EditorAction action;
    action.kind_ = kind;
    action.motion_ = motion;
    action.count_ = count == 0 ? 1 : count;
    action.has_count_ = has_count;

    //如果之前用 "a 选了寄存器, 这个动作带走它.
    action.register_ = pending_register_;
    pending_register_.reset();
    pending_text_object_ = false;
    text_object_inner_ = true;

    //动作已经生成, 所有解析状态回到初始.
    count_ = 0;
    prefix_ = Prefix::None;
    pending_operator_ = PendingOperator::None;
    operator_count_ = 1;
    operator_has_count_ = false;
    return action;
}

EditorAction NormalModeParser::MakeAction(ActionKind kind, std::optional<Motion> motion) {
    return MakeExplicitAction(kind, motion,
                              count_ == 0 ? 1 : count_,
                              count_ != 0);
}

void NormalModeParser::Cancel() {
    count_ = 0;
    prefix_ = Prefix::None;
    pending_operator_ = PendingOperator::None;
    operator_count_ = 1;
    operator_has_count_ = false;
    pending_register_.reset();
    pending_text_object_ = false;
    text_object_inner_ = true;
}

bool NormalModeParser::IsIdle() const {
    return prefix_ == Prefix::None &&
           pending_operator_ == PendingOperator::None &&
           count_ == 0;
}

EditorAction NormalModeParser::FeedOperator(KeyEvent key) {
    //此时已经按下了 d/c/y, 正在等待它后面的 motion.

    // g 前缀可以接 gg / ge / gE.
    if (prefix_ == Prefix::G) {
        if (key.code_ == KeyCode::Character) {
            if (key.value_ == 'g') return EmitOperatorMotion(Motion::FileStart);
            if (key.value_ == 'e') return EmitOperatorMotion(Motion::WordEndBackward);
            if (key.value_ == 'E') return EmitOperatorMotion(Motion::BigWordEndBackward);
        }
        Cancel();
        return {};
    }

    if (key.code_ == KeyCode::Escape || key.code_ != KeyCode::Character) {
        Cancel();
        return {};
    }

    const char value = key.value_;

    //i/a 之后, 下一个字符就是 text object 的对象字符.
    if (pending_text_object_) {
        const bool valid =
            value == 'w' || value == 'W' || value == 's' || value == 'p' ||
            value == '(' || value == ')' || value == '[' || value == ']' ||
            value == '{' || value == '}' || value == '<' || value == '>' ||
            value == '"' || value == '\'' || value == '`' ||
            value == 'b' || value == 'B';
        if (!valid) {
            Cancel();
            return {};
        }
        const bool inner = text_object_inner_;
        pending_text_object_ = false;
        EditorAction action = EmitOperatorMotion(Motion::TextObject);
        action.character_ = value;
        action.text_object_inner_ = inner;
        return action;
    }

    //数字: 继续累积 motion 的 count. 单独按 0 是行首 motion.
    if (value >= '0' && value <= '9') {
        if (value == '0' && count_ == 0) {
            return EmitOperatorMotion(Motion::LineStart);
        }
        if (count_ == 0) {
            count_ = static_cast<std::size_t>(value - '0');
        } else {
            count_ = AppendCountDigit(count_, static_cast<std::size_t>(value - '0'));
        }
        return {};
    }

    if (value == 'g') {
        prefix_ = Prefix::G;
        return {};
    }

    // operator 后的 i/a: 开始 text object.
    if ((value == 'i' || value == 'a') &&
        (pending_operator_ == PendingOperator::Delete ||
         pending_operator_ == PendingOperator::Change ||
         pending_operator_ == PendingOperator::Yank)) {
        pending_text_object_ = true;
        text_object_inner_ = (value == 'i');
        return {};
    }

    // dd / cc / yy / << / >>: 同一 operator 按两次, 变成整行操作.
    if (value == 'd' || value == 'c' || value == 'y' ||
        value == '<' || value == '>') {
        if ((pending_operator_ == PendingOperator::Delete && value == 'd') ||
            (pending_operator_ == PendingOperator::Change && value == 'c') ||
            (pending_operator_ == PendingOperator::Yank && value == 'y') ||
            (pending_operator_ == PendingOperator::IndentLeft && value == '<') ||
            (pending_operator_ == PendingOperator::IndentRight && value == '>')) {
            return EmitDoubledOperator();
        }
        Cancel();
        return {};
    }

    switch (value) {
    case 'h': return EmitOperatorMotion(Motion::Left);
    case 'j': return EmitOperatorMotion(Motion::Down);
    case 'k': return EmitOperatorMotion(Motion::Up);
    case 'l': return EmitOperatorMotion(Motion::Right);
    case '^': return EmitOperatorMotion(Motion::FirstNonBlank);
    case '$': return EmitOperatorMotion(Motion::LineEnd);
    case 'G': return EmitOperatorMotion(Motion::FileEnd);
    // 无 count 时是括号匹配; 有 count 时是按百分比跳行.
    case '%': return EmitOperatorMotion(Motion::Percent);
    case 'w': return EmitOperatorMotion(Motion::WordForward);
    case 'e': return EmitOperatorMotion(Motion::WordEnd);
    case 'b': return EmitOperatorMotion(Motion::WordBackward);
    case 'W': return EmitOperatorMotion(Motion::BigWordForward);
    case 'E': return EmitOperatorMotion(Motion::BigWordEnd);
    case 'B': return EmitOperatorMotion(Motion::BigWordBackward);
    // 搜索也可以作为 operator 的 motion.
    case '/': return EmitOperatorMotion(Motion::SearchForward);
    case '?': return EmitOperatorMotion(Motion::SearchBackward);
    case 'n': return EmitOperatorMotion(Motion::SearchNext);
    case 'N': return EmitOperatorMotion(Motion::SearchPrevious);
    default:
        Cancel();
        return {};
    }
}

EditorAction NormalModeParser::EmitOperatorMotion(Motion motion) {
    const std::size_t motion_count = count_ == 0 ? 1 : count_;
    const std::size_t total = MultiplyCount(operator_count_, motion_count);
    const bool has_count = operator_has_count_ || count_ != 0;

    ActionKind kind = ActionKind::Delete;
    if (pending_operator_ == PendingOperator::Change) {
        kind = ActionKind::Change;
    } else if (pending_operator_ == PendingOperator::Yank) {
        kind = ActionKind::Yank;
    } else if (pending_operator_ == PendingOperator::IndentLeft) {
        kind = ActionKind::IndentLeft;
    } else if (pending_operator_ == PendingOperator::IndentRight) {
        kind = ActionKind::IndentRight;
    }

    return MakeExplicitAction(kind, motion, total, has_count);
}

EditorAction NormalModeParser::EmitDoubledOperator() {
    const std::size_t total =
        MultiplyCount(operator_count_, count_ == 0 ? 1 : count_);
    const bool has_count = operator_has_count_ || count_ != 0;

    ActionKind kind = ActionKind::DeleteLine;
    if (pending_operator_ == PendingOperator::Change) {
        kind = ActionKind::ChangeLine;
    } else if (pending_operator_ == PendingOperator::Yank) {
        kind = ActionKind::YankLine;
    } else if (pending_operator_ == PendingOperator::IndentLeft) {
        kind = ActionKind::IndentLeftLine;
    } else if (pending_operator_ == PendingOperator::IndentRight) {
        kind = ActionKind::IndentRightLine;
    }

    return MakeExplicitAction(kind, std::nullopt, total, has_count);
}

EditorAction NormalModeParser::Feed(KeyEvent key) {
    if (pending_operator_ != PendingOperator::None) {
        return FeedOperator(key);
    }

    /*
    Feed 的工作方式是"先攒, 凑齐了再交出去".

    具体例子:
      用户依次按 '2'、'j'
        第1次 Feed('2'): 只记住 count=2, 返回空动作, Editor 什么也不做
        第2次 Feed('j'): 已经知道要移动2行, 返回 Move(Down, count=2)

      用户依次按 'g'、'g'
        第1次 Feed('g'): 只记住"已经按了g", 返回空动作
        第2次 Feed('g'): 拼成 gg, 返回 FileStart 动作

      用户依次按 'r'、'X'
        第1次 Feed('r'): 只记住"下一个键是替换字符", 返回空动作
        第2次 Feed('X'): 返回 ReplaceChar, 并带上字符 'X'

      用户依次按 'z'、't'
        第1次 Feed('z'): 只记住 z 前缀
        第2次 Feed('t'): 返回 ScrollTop(把当前行放到屏幕顶部)

      用户依次按 '2'、'0'、'j'
        '2' 开始 count; '0' 因为 count 已经开始了, 所以属于 count 的一部分,
        此时 count=20; 最后 'j' 表示向下移动20行.
        但如果一开始直接按 '0', 它就不是 count, 而是"移动到行首"命令.

    处理顺序:
    1. 如果正在等待 r 的替换字符, 这个字符即使数字也不是 count;
    2. 如果正在等待 g/z 的第二个键, 先把它和前缀组合成命令;
    3. 否则处理普通按键: Esc、数字、g/z/r 前缀、单键命令.
    */

    // ---------- 1. r 正在等待要替换成的字符 ----------
    if (prefix_ == Prefix::Replace) {
        //替换字符允许可打印 ASCII; 另外课程说明中提到可以把 Tab 作为替换字符,
        //所以这里也接受 '\t'. Esc/Enter 等控制键视为取消命令.
        if (key.code_ == KeyCode::Character &&
            (IsPrintable(key.value_) || key.value_ == '\t')) {
            EditorAction action = GenerateCommand(ActionKind::ReplaceChar);
            action.character_ = key.value_;
            return action;
        }

        //非法字符: 整条 r 命令取消. 已经按过的数字前缀也一起丢弃.
        Cancel();
        return {};
    }

    // ---------- 2. g 前缀, 等待 gg / ge / gE ----------
    if (prefix_ == Prefix::G) {
        if (key.code_ == KeyCode::Character) {
            switch (key.value_) {
            case 'g':
                // gg: 无 count 到第一行; [count]gg 到第 count 行.
                // Window 会根据 has_count_/count_ 处理.
                return GenerateMotion(Motion::FileStart);
            case 'e':
                return GenerateMotion(Motion::WordEndBackward);
            case 'E':
                return GenerateMotion(Motion::BigWordEndBackward);
            default:
                break;
            }
        }

        //不认识的 g 组合: 取消,并丢弃当前键.
        Cancel();
        return {};
    }

    // ---------- 3. z 前缀, 等待 zt / zz / zb ----------
    if (prefix_ == Prefix::Z) {
        if (key.code_ == KeyCode::Character) {
            switch (key.value_) {
            case 't':
                return GenerateCommand(ActionKind::ScrollTop);
            case 'z':
                return GenerateCommand(ActionKind::ScrollCenter);
            case 'b':
                return GenerateCommand(ActionKind::ScrollBottom);
            default:
                break;
            }
        }

        Cancel();
        return {};
    }

    if(prefix_ == Prefix::MarkSet || prefix_ == Prefix::MarkJump){
        if(key.code_ == KeyCode::Character && key.value_ >= 'a' && key.value_ <= 'z'){
            EditorAction action = GenerateCommand(prefix_ == Prefix::MarkSet ? 
            ActionKind::setMark : ActionKind::JumpMark);
            action.character_ = key.value_;
            return action;
        }
        Cancel();
        return {};
    }

    // ---------- " 前缀: 选择命名寄存器, 后续命令完成时带走 ----------
    if (prefix_ == Prefix::Register) {
        if (key.code_ == KeyCode::Character &&
            key.value_ >= 'a' && key.value_ <= 'z') {
            pending_register_ = key.value_;
            prefix_ = Prefix::None;
            return {};
        }
        Cancel();
        return {};
    }
    // ---------- q / @ 前缀: 等待宏寄存器字母 ----------
    if (prefix_ == Prefix::MacroStart || prefix_ == Prefix::MacroPlay) {
        if (key.code_ == KeyCode::Character &&
            key.value_ >= 'a' && key.value_ <= 'z') {
            EditorAction action = GenerateCommand(
                prefix_ == Prefix::MacroStart ? ActionKind::StartMacro
                                              : ActionKind::PlayMacro);
            action.character_ = key.value_;
            return action;
        }
        Cancel();
        return {};
    }

    // ---------- 4. 普通状态: Esc 取消所有正在输入的 count/前缀 ----------
    if (key.code_ == KeyCode::Escape) {
        Cancel();
        return {};
    }

    // 当前只处理字符类按键. 本批不实现方向键、Del 等 Normal 命令.
    if (key.code_ != KeyCode::Character) {
        Cancel();
        return {};
    }

    if(key.IsControl('E')){
        return GenerateCommand(ActionKind::ScrollViewDown);
    }
    if(key.IsControl('Y')){
        return GenerateCommand(ActionKind::ScrollViewUp);
    }
    if(key.IsControl('D')){
        return GenerateCommand(ActionKind::HalfPageDown);
    }
    if(key.IsControl('U')){
        return GenerateCommand(ActionKind::HalfPageUp);
    }
    if(key.IsControl('R')){
        return GenerateCommand(ActionKind::Redo);
    }

    const char value = key.value_;

    // ---------- 5. 数字: 作为 count 累积, 不马上产生动作 ----------
    if (value >= '0' && value <= '9') {
        //还没有 count 时输入 0, 它是"移动到行首"命令, 不是 count 的一部分.
        //课程规定 count 不能有前导零.
        if (value == '0' && count_ == 0) {
            return GenerateMotion(Motion::LineStart);
        }

        if (count_ == 0) {
            //value 是 '1'~'9', 开始一个新的 count.
            count_ = static_cast<std::size_t>(value - '0');
        } else {
            //已经在输入 count, 0 也属于 count.
            count_ = AppendCountDigit(count_, static_cast<std::size_t>(value - '0'));
        }
        //count 还没有结束, 返回空动作.
        return {};
    }

    // ---------- 6. 多键命令的第一个键: 先记录前缀, 保留 count ----------
    switch (value) {
    case 'g':
        prefix_ = Prefix::G;
        return {};
    case 'z':
        prefix_ = Prefix::Z;
        return {};
    case 'r':
        prefix_ = Prefix::Replace;
        return {};
    case '"':
        prefix_ = Prefix::Register;
        return {};
    case 'q':
        prefix_ = Prefix::MacroStart;
        return {};
    case '@':
        prefix_ = Prefix::MacroPlay;
        return {};
    default:
        break;
    }

    // ---------- 7. 单键命令 ----------
    switch (value) {
    // Basic 四方向
    case 'h': return GenerateMotion(Motion::Left);
    case 'j': return GenerateMotion(Motion::Down);
    case 'k': return GenerateMotion(Motion::Up);
    case 'l': return GenerateMotion(Motion::Right);

    // 行内与文件移动
    case '^': return GenerateMotion(Motion::FirstNonBlank);
    case '$': return GenerateMotion(Motion::LineEnd);
    case 'G': return GenerateMotion(Motion::FileEnd);
    // 无 count 时是括号匹配; 有 count 时是按百分比跳行.
    case '%': return GenerateMotion(Motion::Percent);

    // word 移动
    case 'w': return GenerateMotion(Motion::WordForward);
    case 'e': return GenerateMotion(Motion::WordEnd);
    case 'b': return GenerateMotion(Motion::WordBackward);
    case 'W': return GenerateMotion(Motion::BigWordForward);
    case 'E': return GenerateMotion(Motion::BigWordEnd);
    case 'B': return GenerateMotion(Motion::BigWordBackward);

    // Basic 模式切换
    case 'i': return GenerateCommand(ActionKind::InsertBefore);
    case 'I': return GenerateCommand(ActionKind::InsertAtFirstNonBlank);
    case 'a': return GenerateCommand(ActionKind::InsertAfter);
    case 'A': return GenerateCommand(ActionKind::InsertAtLineEnd);
    case 'o': return GenerateCommand(ActionKind::OpenLineBelow);
    case 'O': return GenerateCommand(ActionKind::OpenLineAbove);
    case ':': return GenerateCommand(ActionKind::EnterCommandLine);

    // 本批新增的编辑命令
    case 'x': return GenerateCommand(ActionKind::DeleteChar);
    case 'X': return GenerateCommand(ActionKind::DeleteCharBefore);
    case '~': return GenerateCommand(ActionKind::ToggleCase);
    case 'J': return GenerateCommand(ActionKind::JoinLines);
    case '.': return GenerateCommand(ActionKind::Repeat);
    case 'u': return GenerateCommand(ActionKind::Undo);
    case 'U': return GenerateCommand(ActionKind::UndoLine);
    case 'v': return GenerateCommand(ActionKind::VisualChar);
    case 'V': return GenerateCommand(ActionKind::VisualLine);
    case 'm': 
        prefix_ = Prefix::MarkSet;
        return {};
    case '`':
        prefix_ = Prefix::MarkJump;
        return {};
    case 'Q':
        return MakeAction(ActionKind::PlayLastMacro);

    // ===== 操作符: d/c/y 先进入 pending 状态, 等 motion =====
    case '<':
        pending_operator_ = PendingOperator::IndentLeft;
        operator_count_ = count_ == 0 ? 1 : count_;
        operator_has_count_ = count_ != 0;
        count_ = 0;
        return {};
    case '>':
        pending_operator_ = PendingOperator::IndentRight;
        operator_count_ = count_ == 0 ? 1 : count_;
        operator_has_count_ = count_ != 0;
        count_ = 0;
        return {};
    case 'd':
        pending_operator_ = PendingOperator::Delete;
        operator_count_ = count_ == 0 ? 1 : count_;
        operator_has_count_ = count_ != 0;
        count_ = 0;
        return {};
    case 'c':
        pending_operator_ = PendingOperator::Change;
        operator_count_ = count_ == 0 ? 1 : count_;
        operator_has_count_ = count_ != 0;
        count_ = 0;
        return {};
    case 'y':
        pending_operator_ = PendingOperator::Yank;
        operator_count_ = count_ == 0 ? 1 : count_;
        operator_has_count_ = count_ != 0;
        count_ = 0;
        return {};

    // D/C 等价于 d$/c$; Y 等价于 yy.
    case 'D': return MakeAction(ActionKind::Delete, Motion::LineEnd);
    case 'C': return MakeAction(ActionKind::Change, Motion::LineEnd);
    case 'Y': return MakeAction(ActionKind::YankLine);

    // 粘贴操作.
    case 'p': return MakeAction(ActionKind::PutAfter);
    case 'P': return MakeAction(ActionKind::PutBefore);

    // 搜索.
    case '/': return MakeAction(ActionKind::EnterSearchForward);
    case '?': return MakeAction(ActionKind::EnterSearchBackward);
    case 'n': return MakeAction(ActionKind::SearchNext);
    case 'N': return MakeAction(ActionKind::SearchPrevious);
    default:
        break;
    }

    //不支持的按键: 取消当前输入,不执行任何动作.
    Cancel();
    return {};
}

EditorAction NormalModeParser::GenerateMotion(Motion motion) {
    return MakeAction(ActionKind::Move, motion);
}

EditorAction NormalModeParser::GenerateCommand(ActionKind kind) {
    return MakeAction(kind);
}

} // namespace sjtu
