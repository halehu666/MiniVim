/*
Command.hpp
用来将NormalMode下的用户输入转化成Editor可以看懂的EditorAction.
Advanced 第一批改造:
1. EditorAction 增加 count 字段, 让 h/j/k/l/0/$/^/gg/G/单词移动等命令支持 [count];
2. NormalModeParser 变成有状态解析器, 记录正在输入的数字、g 前缀、z 前缀、r 的等待字符;
3. 增加本批命令需要的 ActionKind.
*/
#ifndef MINIVIM_COMMAND_HPP
#define MINIVIM_COMMAND_HPP

#include <optional>

#include "Key.hpp"
#include "Types.hpp"


namespace sjtu {

//ActionKind是给NormalMode的用户命令的简单枚举类.
//这些是已经实现的Basic动作,以及本批新增的Advanced动作.
enum class ActionKind {
    //这些是Basic部分需要的ActionKind,None是占位符,Move表示包括hjkl在内的移动,后面分别对应i,a,:
    None,
    Move,
    InsertBefore,
    InsertAfter,
    InsertAtFirstNonBlank, // I
    InsertAtLineEnd,       // A
    OpenLineBelow,         // o
    OpenLineAbove,         // O
    EnterCommandLine,
    // ===== 本批 Advanced 新增 =====
    JoinLines,          // J: 合并当前行及后面若干行
    ReplaceChar,        // [count]r{char}: 替换当前行从光标开始的 count 个字符
    DeleteChar,         // [count]x: 删除光标处开始的 count 个字符
    DeleteCharBefore,   // [count]X: 删除光标前的 count 个字符
    ToggleCase,         // [count]~: 翻转当前行最多 count 个字符的大小写
    Repeat,             // .: 重复上一次修改
    Undo,               // u
    UndoLine,           // U: 撤销当前行最近的修改
    Redo,               // <C-r>
    VisualChar,         // v
    VisualLine,         // V
    ScrollTop,          // zt: 当前行放到窗口最上方
    ScrollCenter,       // zz: 当前行放到窗口中间
    ScrollBottom,       // zb: 当前行放到窗口最下方
    ScrollViewDown,
    ScrollViewUp,
    HalfPageDown,      // <C-d>
    HalfPageUp,        // <C-u>

    // ===== 操作符(operator) =====
    Delete,             // d{motion}
    Change,             // c{motion}
    Yank,               // y{motion}
    DeleteLine,         // dd
    ChangeLine,         // cc
    YankLine,           // yy / Y
    PutAfter,           // p
    PutBefore,          // P

    // ===== 缩进 operator =====
    IndentLeft,         // <{motion}
    IndentRight,        // >{motion}
    IndentLeftLine,     // <<
    IndentRightLine,    // >>

    // ===== 搜索 =====
    EnterSearchForward, // /
    EnterSearchBackward,// ?
    SearchNext,         // n
    SearchPrevious,      // N

    setMark,
    JumpMark,

    // ===== 命名寄存器与宏 =====
    StartMacro,         // q{a-z}
    PlayMacro,          // @{a-z}
    PlayLastMacro       // Q
};

//EditorAction是在NormalMode下我们的Editor真正收到的指令.
//
//可以先把它想成"编辑器内部的一张命令单":
//  输入 3l  -> kind=Move, motion=Right, count=3, has_count=true
//  输入 G   -> kind=Move, motion=FileEnd, count=1, has_count=false
//  输入 rX  -> kind=ReplaceChar, character='X', count=1
//  输入 2rX -> kind=ReplaceChar, character='X', count=2
//  输入 zt  -> kind=ScrollTop
//Editor 只要看这张命令单, 就知道要做什么, 不需要再关心用户刚刚按了哪些键.
struct EditorAction {
    ActionKind kind_{ActionKind::None};

    //当kind_ = Move时,motion_才有意义.
    std::optional<Motion> motion_{};

    //命令前面的 [count]. count_至少为1; has_count_表示用户是否真的输入了数字前缀.
    //例如 G 和 1G 必须区分: G 到末行, 1G 到第1行.
    std::size_t count_{1};
    bool has_count_{false};

    //替换命令需要知道要替换成哪个字符, 例如 rX 中保存 'X'.
    //或者 ma / `a、q{a}、@{a} 中的字母.
    //只有对应 kind_ 时才有意义.
    std::optional<char> character_{};

    //"{register} 前缀选中的寄存器. 没有前缀时为空, 使用 unnamed register.
    std::optional<char> register_{};

    //text object: inner/outer 由对象前 i/a 决定, character_ 保存对象字符.
    bool text_object_inner_{true};

    //说明: Basic 只给了 kind_ 和 motion_ 两个字段. 上面的字段都有默认值,
    //因此原来 {ActionKind::Move, motion} 这样的初始化仍然合法.
};


class NormalModeParser {
/*
这个类用来处理用户按键的输入.

Basic 中每条命令都是单按键, 所以 Feed 每次都会返回一个完整动作.
Advanced 开始出现多按键命令, 例如:
    2j       -> '2' 先只记录 count, 'j' 时才产生 Move 动作
    gg / ge  -> 'g' 先进入前缀状态, 再根据下一个键决定动作
    zt/zz/zb -> 'z' 先进入前缀状态
    rX       -> 'r' 先进入等待替换字符状态
所以 Feed 在"命令还没有输完"时必须返回 ActionKind::None(默认动作),
Editor 会忽略它, 等待下一个按键.
*/
public:
//把用户传入的新的key喂给parser,从parser生成当前的EditorAction,稍后转给Editor执行.
//如果按键是 count、前缀或等待中的字符,则返回默认的 EditorAction.
    EditorAction Feed(KeyEvent key);

    //当前是否处于 Normal 命令的起点(没有 count、前缀、待处理 operator).
    bool IsIdle() const;

private:
    //解析器当前正在等待什么.
    //None   : 没有前缀,正在输入普通命令或数字
    //G      : 已经输入 g,等待 g/e/E
    //Z      : 已经输入 z,等待 t/z/b
    //Replace: 已经输入 r,等待一个可替换的字符
    enum class Prefix {
        None,
        G,
        Z,
        Replace,
        MarkSet,
        MarkJump,
        Register,      // 已经按了 ", 等待 a-z
        MacroStart,    // 已经按了 q, 等待 a-z
        MacroPlay      // 已经按了 @, 等待 a-z
    };

    //把当前 count 和动作种类打包成 EditorAction,并清空解析状态.
    //注意: 必须在动作真正完成时调用,不能数字还没输完就清空 count.
    EditorAction MakeAction(ActionKind kind, std::optional<Motion> motion = std::nullopt);

    //用显式给出的 count 打包动作. 操作符两侧 count 相乘后用它.
    EditorAction MakeExplicitAction(ActionKind kind, std::optional<Motion> motion,
                                    std::size_t count, bool has_count);

    //两个辅助函数,从motion/actionkind直接生成对应editoraction.
    EditorAction GenerateMotion(Motion motion);
    EditorAction GenerateCommand(ActionKind kind);

    //处理 d/c/y 已经按下、正在等待 motion 的状态.
    EditorAction FeedOperator(KeyEvent key);
    //把待执行的 operator 和刚输入的 motion 组合成完整动作.
    EditorAction EmitOperatorMotion(Motion motion);
    //dd / cc / yy: 连续按两次相同 operator, 范围强制为整行.
    EditorAction EmitDoubledOperator();

    //取消正在进行的解析: 清空 count、前缀和待执行的 operator.
    void Cancel();

    // operator 也有自己的 count. 例如:
    //   2d3w -> d 前面的2和 motion 前面的3相乘, 共6个w.
    //   2dd  -> count 为2行.
    enum class PendingOperator {
        None,
        Delete,
        Change,
        Yank,
        IndentLeft,
        IndentRight,
    };
    PendingOperator pending_operator_{PendingOperator::None};
    std::size_t operator_count_{1};
    bool operator_has_count_{false};

    //当前累计的数字.count_ == 0 表示还没有输入 count.
    //这样设计是因为合法 count 至少是1, 0 只在"没有 count"时作为 0 移动命令处理.
    std::size_t count_{0};

    //当前前缀状态.
    Prefix prefix_{Prefix::None};

    //已经通过 "a 选中的寄存器; 下一个完成的 EditorAction 会带走它.
    std::optional<char> pending_register_{};

    //operator 已经按了 i 或 a, 等待 text object 的对象字符.
    bool pending_text_object_{false};
    bool text_object_inner_{true};
};

} // namespace sjtu

#endif // MINIVIM_COMMAND_HPP
