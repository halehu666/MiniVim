/*
Editor.hpp
Editor负责协调各个模块,保存当前模式,并根据输入调用Buffer和Window完成编辑.
你可以沿着Run -> ProcessKey -> 各模式的处理函数阅读程序,再看RefreshScreen如何把结果显示出来.

Advanced 第一批补充:
1. 接收带 count 的 EditorAction;
2. 新增 J/r/~/x/X 等简单编辑动作的实现入口;
3. 补全 :w :q :wq :e 以及 ! 和可选文件名参数的处理;
4. 增加 unnamed register, 并实现 d/c/y 操作符和 p/P 粘贴;
5. 增加 / ? n N 搜索.
*/
#ifndef MINIVIM_EDITOR_HPP
#define MINIVIM_EDITOR_HPP

#include <array>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "Buffer.hpp"
#include "Command.hpp"
#include "Renderer.hpp"
#include "Terminal.hpp"
#include "Types.hpp"
#include "Window.hpp"


namespace sjtu {

struct TextRange;

class Editor {

public:
    explicit Editor(const std::filesystem::path& path = {});

    //编辑器的主循环,直到用户要求退出
    void Run();
    bool IsRunning() const noexcept;

private:
    //屏幕刷新,生成新的一帧,在Run循环中第一个调用
    void RefreshScreen();

    //总执行逻辑,根据Key和Mode分发给下属函数来处理
    void ProcessKey(KeyEvent key);

    //ProcessKey的下属函数之一,Editor对NormalMode下的Action的执行
    void Execute(const EditorAction& action);

    //ProcessKey的下属函数之一,Editor在InsertMode下对于KeyEvent的处理逻辑
    void EnterInsert(Position position, char command = 0, std::size_t count = 1);
    void LeaveInsert();
    void HandleInsert(KeyEvent key);

    //Visual 模式.
    void HandleVisual(KeyEvent key);
    void EnterVisual(bool linewise, std::size_t count, bool has_count);
    void EnterVisualExact(bool linewise, std::size_t size);
    void LeaveVisual();
    void ApplyVisualOperator(char op);
    void UpdateVisualLast();
    //重复执行一次 insert session, 供 [count]i/I/a/A/o/O 使用.
    void RepeatInsertSessions(char command, const std::vector<KeyEvent>& keys,
                              std::size_t remaining);
    //. 重复上一次修改.
    void RepeatLastChange(std::size_t count, bool has_count);

    //ProcessKey的下属函数之一,Editor在CommandMode下对于KeyEvent的处理逻辑
    void HandleCommandLine(KeyEvent key);
    void ExecuteCommandLine();
    void LeaveCommandLine();

    // ===== 搜索 / ? n N =====
    //进入搜索输入模式, 在底部输入要查找的字面串.
    void StartSearch(bool backward, std::size_t count);
    //搜索输入模式中的按键处理: 可打印字符追加, Enter 执行, Esc 取消.
    void HandleSearch(KeyEvent key);
    //提交当前搜索框中的字符串.
    void ExecuteSearch();
    //从当前光标开始按方向查找第 count 个匹配.
    void PerformSearch(const std::string& query, bool backward, std::size_t count);
    //只计算目标位置, 不移动光标. 没有匹配时返回空.
    std::optional<Position> FindSearchTarget(const std::string& query,
                                             bool backward,
                                             std::size_t count) const;
    // n/N: 重复上一次搜索; reverse 表示反转上次方向.
    void RepeatSearch(bool reverse, std::size_t count);

    //保存当前 Buffer. path 为空表示保存到当前文件名; 非空表示保存到 path.
    //失败时写入 message_ 并返回 false.
    bool SaveBuffer(const std::filesystem::path& path = {});

    // ===== 本批新增: 简单文本编辑动作 =====
    //J: 合并当前行开始的 count 行(实际按 max(2,count) 处理).
    void JoinLines(std::size_t count);
    //[count]r{value}: 把从光标开始的 count 个字符替换成 value.
    void ReplaceCharacter(char value, std::size_t count);
    //[count]x: 删除从光标开始的字符.
    void DeleteCharacter(std::size_t count, std::optional<char> reg = std::nullopt);
    //[count]X: 删除光标之前的字符.
    void DeleteCharacterBefore(std::size_t count,
                               std::optional<char> reg = std::nullopt);
    //[count]~: 翻转当前行内最多 count 个字符的大小写.
    void ToggleCase(std::size_t count);

    // ===== d/c/y 操作符 =====
    //kind 是 Delete(删除)/Change(修改)/Yank(复制).
    //motion 和 count 决定操作范围.
    void ExecuteOperator(ActionKind kind, Motion motion,
                         std::size_t count, bool has_count,
                         std::optional<char> reg = std::nullopt,
                         std::optional<Position> forced_target = std::nullopt);
    void ApplyOperatorRange(ActionKind kind, const TextRange& range,
                            std::optional<char> reg);
    //dd / cc / yy: 连续两次 operator, 范围是整行.
    void ExecuteLineOperator(ActionKind kind, std::size_t count,
                             std::optional<char> reg = std::nullopt);
    //d/c/y + text object.
    void ExecuteTextObjectOperator(ActionKind kind, char object, bool inner,
                                   std::size_t count,
                                   std::optional<char> reg = std::nullopt);
    //p/P: 把 register 粘贴到当前行之后/之前.
    void PutRegister(bool before, std::size_t count,
                     std::optional<char> reg = std::nullopt);

    //用 path 的内容替换当前 Buffer,并重置光标/视口.
    //用于 :e / :e! 以及重新加载当前文件.
    bool LoadBuffer(const std::filesystem::path& path);

    void JumpMark(char name);

    //一个寄存器的简化记录: 文本内容 + 是否为行级内容.
    //d/c/y/x/X 会写入它, p/P 会读取它.
    struct RegisterEntry {
        std::string text;
        bool linewise{false};
    };

    //取得命令写/读的寄存器; 未指定时是 unnamed.
    RegisterEntry& RegisterFor(std::optional<char> name);
    const RegisterEntry& RegisterFor(std::optional<char> name) const;
    //写入寄存器; 命名寄存器操作同时更新 unnamed (Vim 行为).
    void StoreRegister(std::optional<char> name, RegisterEntry entry);

    //宏录制和回放.
    void StartMacro(char name);
    void StopMacro();
    void ExecuteMacro(char name, std::size_t count);
    void RecordMacroKey(KeyEvent key);

    Buffer buffer_; //文件的实际内容
    Terminal terminal_; //读取按键,向终端输出,管理终端设置
    Window window_; //光标和当前可见区域
    Renderer renderer_; //根据内容和状态生成要输出的画面
    NormalModeParser normal_parser_; //把Normal模式的按键转换成EditorAction

    Mode mode_{Mode::Normal}; //当前编辑模式
    std::string command_; //命令行/搜索模式下已经输入的内容
    std::string message_; //底部的提示或错误信息
    bool running_{true}; //设为false后结束主循环

    //行号显示选项.
    bool number_{false};
    bool relativenumber_{false};

    //搜索状态.
    std::size_t search_count_{1};
    bool search_backward_{false};      //本次搜索输入的方向: false=向前, true=向后
    std::string last_search_;          //上一次提交的搜索串
    bool last_search_backward_{false}; //上一次搜索的方向

    //搜索作为 d/c/y 的 motion 时, 等待搜索输入完成后执行 operator.
    bool operator_search_pending_{false};
    ActionKind operator_search_kind_{ActionKind::None};
    Motion operator_search_motion_{Motion::SearchForward};
    std::size_t operator_search_count_{1};
    bool operator_search_has_count_{false};
    std::optional<char> operator_search_register_{};

    //未命名寄存器和 a-z 命名寄存器.
    RegisterEntry unnamed_register_;
    std::array<RegisterEntry, 26> named_registers_{};

    //宏录制状态.
    bool recording_{false};
    char recording_register_{0};
    std::string recording_keys_;
    char last_recorded_register_{0};
    bool replaying_macro_{false};

    // 一次完整命令只产生一条撤销记录。重复命令还要求文本有净变化。
    struct RepeatRecord {
        EditorAction action{};
        std::vector<KeyEvent> keys;
        std::string search;
        char visual_op{0};
        bool linewise{false};
        std::size_t visual_size{1};
    };
    struct Snapshot {
        std::vector<std::string> lines;
        Position cursor;
        std::size_t revision;
    };
    struct PendingEdit {
        Snapshot before;
        RepeatRecord change;
    };
    struct LineSnapshot {
        Position cursor;
        std::string text;
    };
    void BeginEdit(const EditorAction& action);
    void FinishEdit();
    void RestoreHistory(std::size_t count, bool redo);
    void PerformLineUndo();
    std::optional<RepeatRecord> last_change_;
    std::optional<PendingEdit> pending_edit_;
    std::vector<Snapshot> undo_stack_;
    std::vector<Snapshot> redo_stack_;
    std::optional<LineSnapshot> line_undo_;
    bool macro_has_edit_{false};

    //Visual 模式状态.
    bool visual_linewise_{false};
    Position visual_anchor_{};
    std::size_t visual_count_{0};
    bool visual_g_pending_{false};
    bool visual_want_eol_{false};
    std::size_t visual_want_{0};
    bool visual_has_last_{false};
    bool visual_last_linewise_{false};
    std::size_t visual_last_size_{1};

    //当前 Insert session 的按键记录, 用于 [count]i/I/a/A/o/O.
    std::vector<KeyEvent> insert_keys_;
    char insert_command_{0};       // 'i','I','a','A','o','O'
    std::size_t insert_count_{1};  // 插入命令的 count
    bool insert_recording_{false}; // 是否正在记录当前 Insert session
};

} // namespace sjtu

#endif // MINIVIM_EDITOR_HPP
