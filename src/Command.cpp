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

} // namespace

EditorAction NormalModeParser::MakeAction(ActionKind kind, std::optional<Motion> motion) {
    EditorAction action;
    action.kind_ = kind;
    action.motion_ = motion;

    //没有输入 count 时默认执行一次.
    action.count_ = count_ == 0 ? 1 : count_;
    action.has_count_ = count_ != 0;

    //动作已经生成,解析状态回到初始.
    count_ = 0;
    prefix_ = Prefix::None;
    return action;
}

void NormalModeParser::Cancel() {
    count_ = 0;
    prefix_ = Prefix::None;
}

EditorAction NormalModeParser::Feed(KeyEvent key) {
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

    // word 移动
    case 'w': return GenerateMotion(Motion::WordForward);
    case 'e': return GenerateMotion(Motion::WordEnd);
    case 'b': return GenerateMotion(Motion::WordBackward);
    case 'W': return GenerateMotion(Motion::BigWordForward);
    case 'E': return GenerateMotion(Motion::BigWordEnd);
    case 'B': return GenerateMotion(Motion::BigWordBackward);

    // Basic 模式切换
    case 'i': return GenerateCommand(ActionKind::InsertBefore);
    case 'a': return GenerateCommand(ActionKind::InsertAfter);
    case ':': return GenerateCommand(ActionKind::EnterCommandLine);

    // 本批新增的编辑命令
    case 'x': return GenerateCommand(ActionKind::DeleteChar);
    case 'X': return GenerateCommand(ActionKind::DeleteCharBefore);
    case '~': return GenerateCommand(ActionKind::ToggleCase);
    case 'J': return GenerateCommand(ActionKind::JoinLines);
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
