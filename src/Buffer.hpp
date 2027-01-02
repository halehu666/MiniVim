#ifndef MINIVIM_BUFFER_HPP
#define MINIVIM_BUFFER_HPP

#include <array>
#include <filesystem>
#include <vector>
#include "Types.hpp"

namespace sjtu {

class Buffer {
/*
Buffer.cpp
Buffer即缓冲区.在我们的MiniVim中,Buffer是用来存储文件的实际内容的.
我们保证在Buffer中只含有可打印字符,即[0x20,0x7E]以及\t.
我们约定,当你MiniVim打开一个不含有内容的文件时,不应该让lines_.empty(),
而应该让lines含有一个空的string作为占位.即表明文件当前只有一行且是空行.

Advanced 第一批为文件操作和简单编辑补充的内容:
1. IsModified() 判断"自上次保存以来是否发生过修改", 供 :q 判断能否退出;
2. had_trailing_newline_ 记录打开文件时末尾是否有换行, 使 :w 在无修改时
   保持原文件的末尾换行状态, 而有修改时按课程要求补上换行;
3. SetLine / EraseLine 供 J、r、~、x、X 等较高层操作复用;
4. HasFileName / GetPath 供 Editor 判断并重新加载当前文件.
*/
public:
    explicit Buffer(const std::filesystem::path& path = {});
    explicit Buffer(std::vector<std::string> lines, std::filesystem::path path = {});

    std::size_t GetLineCount() const;
    const std::string& GetLineAt(std::size_t row) const;
    //undo/redo 用: 保存和恢复全部文本行.
    std::vector<std::string> SnapshotLines() const;
    void RestoreLines(std::vector<std::string> lines, std::size_t revision);
    std::size_t Revision() const { return revision_; }
    bool HasSameText(const std::vector<std::string>& lines) const { return lines_ == lines; }
    std::string GetDisplayName() const;
    bool IsModified() const ;

    //当前 Buffer 是否有关联的文件名. 没有文件名时 :w/:q/:e 的若干行为会失败.
    bool HasFileName() const;
    //当前关联的文件路径. 供 :e 重新加载同名文件使用.
    const std::filesystem::path& GetPath() const;

    void InsertCharacter(std::size_t row, std::size_t column, char value);
    void EraseCharacter(std::size_t row, std::size_t column);
    void SplitLine(std::size_t row, std::size_t column);
    void JoinLine(std::size_t row);
    void Save();
    void SaveAs(const std::filesystem::path& path);

    // ===== 本批新增的底层行操作 =====
    //直接替换一整行的内容. 供 r/~ 等按行构造结果的命令使用.
    //即使新旧内容相同, 调用它也代表发生了一次编辑(例如 r 替换成相同字符),
    //所以它会更新版本号.
    void SetLine(std::size_t row, std::string value);
    //删除一整行; 如果删完后没有任何行, 自动补回一个空行, 维持 lines_ 非空的不变量.
    void EraseLine(std::size_t row);
    //在 row 前插入一整行; row 可以等于行数(表示追加到末尾).
    //p/P 的行级粘贴和字符级粘贴跨行时会用到.
    void InsertLine(std::size_t row, std::string value);
    void SetMark(char name,Position position);
    bool GetMark(char name,Position& position) const;

private:
    //把当前内容写进 path. trailing_newline 表示最后一行后是否输出换行.
    //写文件失败会抛出异常, 让 Editor 捕获后保持编辑器状态不变.
    void WriteTo(const std::filesystem::path& path, bool trailing_newline) const;

    //保存时是否需要给最后一行补换行.
    //无修改时保持原文件状态; 有修改时按课程要求补换行;
    //特殊地, 整个 Buffer 只有一个空行且是被修改后的空内容时, 不产生多余换行.
    bool ShouldWriteTrailingNewline() const;

    struct MarkEntry{
        Position position{};
        bool valid{false};
    };
    std::array<MarkEntry,26> marks_{};
    std::vector<std::string> lines_; //文件每行的字符内容,不包含末尾换行符
    std::filesystem::path path_;    //打开文件的路径

    // 撤销可回到保存点，随后产生的新分支不能复用旧版本号。
    void MarkEdited() { revision_ = ++next_revision_; }
    std::size_t revision_{0};
    std::size_t saved_revision_{0};
    std::size_t next_revision_{0};
    //打开(或上次保存)的文件末尾是否有换行.
    bool had_trailing_newline_{false};
};

} // namespace sjtu

#endif // MINIVIM_BUFFER_HPP
