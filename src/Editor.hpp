/*
Editor.hpp
Editor负责协调各个模块,保存当前模式,并根据输入调用Buffer和Window完成编辑.
你可以沿着Run -> ProcessKey -> 各模式的处理函数阅读程序,再看RefreshScreen如何把结果显示出来.

Advanced 第一批补充:
1. 接收带 count 的 EditorAction;
2. 新增 J/r/~/x/X 等简单编辑动作的实现入口;
3. 补全 :w :q :wq :e 以及 ! 和可选文件名参数的处理;
4. 增加 unnamed register,为以后实现 p/P 做准备(x/X 会写入它).
*/
#ifndef MINIVIM_EDITOR_HPP
#define MINIVIM_EDITOR_HPP

#include <filesystem>
#include <string>

#include "Buffer.hpp"
#include "Command.hpp"
#include "Renderer.hpp"
#include "Terminal.hpp"
#include "Types.hpp"
#include "Window.hpp"


namespace sjtu {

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
    void EnterInsert(Position position);
    void LeaveInsert();
    void HandleInsert(KeyEvent key);

    //ProcessKey的下属函数之一,Editor在CommandMode下对于KeyEvent的处理逻辑
    void HandleCommandLine(KeyEvent key);
    void ExecuteCommandLine();
    void LeaveCommandLine();

    //保存当前 Buffer. path 为空表示保存到当前文件名; 非空表示保存到 path.
    //失败时写入 message_ 并返回 false.
    bool SaveBuffer(const std::filesystem::path& path = {});

    // ===== 本批新增: 简单文本编辑动作 =====
    //J: 合并当前行开始的 count 行(实际按 max(2,count) 处理).
    void JoinLines(std::size_t count);
    //[count]r{value}: 把从光标开始的 count 个字符替换成 value.
    void ReplaceCharacter(char value, std::size_t count);
    //[count]x: 删除从光标开始的字符.
    void DeleteCharacter(std::size_t count);
    //[count]X: 删除光标之前的字符.
    void DeleteCharacterBefore(std::size_t count);
    //[count]~: 翻转当前行内最多 count 个字符的大小写.
    void ToggleCase(std::size_t count);

    //用 path 的内容替换当前 Buffer,并重置光标/视口.
    //用于 :e / :e! 以及重新加载当前文件.
    bool LoadBuffer(const std::filesystem::path& path);

    //一个寄存器的简化记录: 文本内容 + 是否为行级内容.
    //本批只实现 x/X, 它们写入字符级内容; 行级字段为以后 d/dd/y/yy/p/P 预留.
    struct RegisterEntry {
        std::string text;
        bool linewise{false};
    };

    Buffer buffer_; //文件的实际内容
    Terminal terminal_; //读取按键,向终端输出,管理终端设置
    Window window_; //光标和当前可见区域
    Renderer renderer_; //根据内容和状态生成要输出的画面
    NormalModeParser normal_parser_; //把Normal模式的按键转换成EditorAction

    Mode mode_{Mode::Normal}; //当前编辑模式
    std::string command_; //命令行模式下已经输入的内容,不含开头的冒号
    std::string message_; //底部的提示或错误信息
    bool running_{true}; //设为false后结束主循环

    //未命名寄存器. x/X 会写入它; 以后实现 p/P 时直接从这里读取.
    RegisterEntry unnamed_register_;
};

} // namespace sjtu

#endif // MINIVIM_EDITOR_HPP
