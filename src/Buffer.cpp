#include "Buffer.hpp"

#include <cstddef>
#include <fstream>
#include <stdexcept>
#include <string>
#include <utility>


namespace sjtu {

namespace {

//判断已有文件最后一个字节是不是换行符.
//只在加载文件时调用; 文件不存在、为空或读取失败都返回 false.
bool FileHasTrailingNewline(const std::filesystem::path& path) {
    if (path.empty()) {
        return false;
    }

    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    if (error || size == 0) {
        return false;
    }

    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return false;
    }

    input.seekg(-1, std::ios::end);
    char last = 0;
    input.get(last);
    return last == '\n';
}

} // namespace

Buffer::Buffer(const std::filesystem::path& path) {
    path_ = path;

    if (!path_.empty()) {
        std::ifstream input(path_);
        std::string tmp;

        //std::getline 会去掉每行末尾的 '\n', 正好符合 Buffer 不存换行的约定.
        while (std::getline(input, tmp)) {
            lines_.push_back(tmp);
        }

        //记住原文件末尾有没有换行. 它只影响 :w 时最后一行是否补换行.
        had_trailing_newline_ = FileHasTrailingNewline(path_);
    }

    //空文件(或读不到)也要保留一个空行作为占位.
    if (lines_.empty()) {
        lines_.push_back("");
    }
}

Buffer::Buffer(std::vector<std::string> lines, std::filesystem::path path) {
    path_ = path;
    lines_ = std::move(lines);
    if (lines_.empty()) {
        lines_.push_back("");
    }

    //这个构造函数通常用于测试或由外部提供内容; 若 path 指向已有文件,
    //仍按磁盘上的末尾换行状态记录,便于后续保存.
    had_trailing_newline_ =
        !path_.empty() && FileHasTrailingNewline(path_);
}

std::size_t Buffer::GetLineCount() const {
    return lines_.size();
}

std::vector<std::string> Buffer::SnapshotLines() const {
    return lines_;
}

void Buffer::RestoreLines(std::vector<std::string> lines, std::size_t revision) {
    lines_ = std::move(lines);
    revision_ = revision;
    if (lines_.empty()) {
        lines_.push_back("");
    }
}

const std::string& Buffer::GetLineAt(std::size_t row) const {
    //返回第row行的内容
    return lines_.at(row);
}

std::string Buffer::GetDisplayName() const {
    //返回文件名,若是新文件,返回"[No Name]"
    if (path_.empty()) {
        return "[No Name]";
    }
    return path_.filename().string();
}

bool Buffer::IsModified() const {
    return revision_ != saved_revision_;
}

bool Buffer::HasFileName() const {
    return !path_.empty();
}

const std::filesystem::path& Buffer::GetPath() const {
    return path_;
}

void Buffer::InsertCharacter(std::size_t row, std::size_t column, char value) {
    if (row >= lines_.size()) {//行号从零开始
        return;
    }

    if (column > lines_[row].size()) {
        column = lines_[row].size();
    }

    lines_[row].insert(column, 1, value);
    MarkEdited();
}

void Buffer::EraseCharacter(std::size_t row, std::size_t column) {
    if (row >= lines_.size()) {
        return;
    }
    if (column >= lines_[row].size()) {
        return;
    }

    lines_[row].erase(column, 1);
    MarkEdited();
}

void Buffer::SplitLine(std::size_t row, std::size_t column) {
    //在第row行第column列分割,即在此处敲了回车键.
    //column 允许等于行长度(在行尾回车).
    if (row >= lines_.size()) {
        return;
    }

    if (column > lines_[row].size()) {
        column = lines_[row].size();
    }

    for (MarkEntry& mark : marks_) {
        if (mark.valid && mark.position.row_ > row) {
            ++mark.position.row_;
        }
    }

    std::string suffix = lines_[row].substr(column);
    lines_[row].erase(column);
    lines_.insert(lines_.begin() + static_cast<std::ptrdiff_t>(row + 1),
                  std::move(suffix));

    MarkEdited();
}

void Buffer::JoinLine(std::size_t row) {
    //把第row + 1行合并进第row行.
    if (row + 1 >= lines_.size()) {
        return;
    }
    for (MarkEntry& mark : marks_) {
        if (!mark.valid) {
            continue;
        }

        if (mark.position.row_ == row + 1) {
            // 被合并掉的行上的标记失效
            mark.valid = false;
        } else if (mark.position.row_ > row + 1) {
            // 下面的标记整体上移一行
            --mark.position.row_;
        }
    }
    lines_[row] += lines_[row + 1];
    lines_.erase(lines_.begin() + static_cast<std::ptrdiff_t>(row + 1));

    MarkEdited();
}

void Buffer::Save() {
    //写入当前关联的文件名. 没有文件名时按 Vim 行为失败.
    if (path_.empty()) {
        throw std::runtime_error("E32: No file name");
    }

    const bool trailing_newline = ShouldWriteTrailingNewline();
    WriteTo(path_, trailing_newline);

    //只有成功写入后才清除修改标志.
    saved_revision_ = revision_;
    had_trailing_newline_ = trailing_newline;
}

void Buffer::SaveAs(const std::filesystem::path& path) {
    if (path.empty()) {
        throw std::runtime_error("E32: No file name");
    }

    const bool trailing_newline = ShouldWriteTrailingNewline();
    WriteTo(path, trailing_newline);

    //课程规定: 原本没有文件名时, 新写入的路径成为当前文件名;
    //原本已有文件名时, 当前文件名保持不变.
    const bool writing_current_file = path_.empty() || path_ == path;
    if (path_.empty()) {
        path_ = path;
    }

    if (writing_current_file) {
        had_trailing_newline_ = trailing_newline;
    }

    //写整个缓冲区成功后, 清除修改状态.
    saved_revision_ = revision_;
}

void Buffer::SetLine(std::size_t row, std::string value) {
    if (row >= lines_.size()) {
        return;
    }

    lines_[row] = std::move(value);
    //只要调用了 SetLine, 就视为一次编辑.
    //例如 r 把字符替换成原本相同的字符, 按课程规则仍应建立修改.
    MarkEdited();
}

void Buffer::EraseLine(std::size_t row) {
    if (row >= lines_.size()) {
        return;
    }
    if(lines_.size() == 1){
        for(MarkEntry& mark: marks_) mark.valid = false;
        if (!lines_[0].empty()) {
            lines_[0].clear();
            MarkEdited();
        }
        return;
    }
    for(MarkEntry& mark: marks_){
        if(mark.valid){
            if(mark.position.row_ == row) mark.valid = false;
            else if(mark.position.row_ > row) -- mark.position.row_;
        }
    }
    lines_.erase(lines_.begin() + static_cast<std::ptrdiff_t>(row));

    MarkEdited();
}

void Buffer::InsertLine(std::size_t row, std::string value) {
    if (row > lines_.size()) {
        row = lines_.size();
    }

    for(MarkEntry& mark: marks_){
        if(mark.valid == false) continue;
        if(mark.position.row_ >= row) ++ mark.position.row_;
    }
    
    lines_.insert(lines_.begin() + static_cast<std::ptrdiff_t>(row),
                  std::move(value));
    MarkEdited();
}

bool Buffer::ShouldWriteTrailingNewline() const {
    /*
    规则来源: README 的 :write 一节.
    - 没有编辑操作: 保持原文件的末尾换行状态;
    - 有编辑操作: 末尾补一个换行;
    - 特殊情况: Buffer 现在只剩一个空行(例如做了整行删除)时,
      不额外输出一个换行, 保持文件"空"的形态.

    为什么要这么麻烦? 举例说明:
      1. 打开文件 "abc" (文件里没有最后那个换行), 什么都不改就 :wq
         文件应该仍然是 "abc", 不能变成 "abc\n".
      2. 打开文件 "abc", 按 x 删除 'a' 变成 "bc", 再 :wq
         因为有编辑操作, 保存时按课程要求补成 "bc\n".
      3. 打开文件 "abc", 按 iX<BS><Esc>
         文本看起来还是 "abc", 但进行过有效编辑, modified=true,
         保存时仍然要补换行.
      4. 匿名 Buffer 一开始只有一个空行, 直接 :wq out.txt
         应写出一个空文件, 而不是包含一个换行的文件.
    */
    if (lines_.size() == 1 && lines_[0].empty()) {
        return !IsModified() && had_trailing_newline_;
    }

    return IsModified() || had_trailing_newline_;
}

void Buffer::WriteTo(const std::filesystem::path& path,
                     bool trailing_newline) const {
    //实际把内容写入 path.
    if (path.empty()) {
        throw std::runtime_error("E32: No file name");
    }

    std::ofstream output(path, std::ios::out | std::ios::trunc);
    if (!output) {
        throw std::runtime_error("cannot open file for writing: " + path.string());
    }

    //一个空行同时是"空文件"和"只有一个空行"的占位.
    //只有无修改且原文件末尾本来有换行时, 才把它写成单独一个 '\n';
    //否则写 0 字节.
    const bool only_empty_line =
        lines_.size() == 1 && lines_[0].empty();

    if (!(only_empty_line && !trailing_newline)) {
        for (std::size_t i = 0; i < lines_.size(); ++i) {
            output << lines_[i];
            if (i + 1 < lines_.size() || trailing_newline) {
                output << '\n';
            }
        }
    }

    output.flush();
    if (!output) {
        throw std::runtime_error("cannot write file: " + path.string());
    }
}

void Buffer::SetMark(char name,Position position){
    if(name < 'a' || name > 'z') return;
    marks_[name - 'a'].position = position;
    marks_[name - 'a'].valid = true;
}

bool Buffer::GetMark(char name,Position& position) const{
    if(name < 'a' || name > 'z') return false;
    if(!marks_[name - 'a'].valid) return false;
    position = marks_[name - 'a'].position;
    return true;
}

} // namespace sjtu
