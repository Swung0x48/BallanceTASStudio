// Counts what CK2 tells about its scripts (CKScriptListener.h): for every root script how often somebody moved it, edited
// what it is made of or read its bookkeeping, who did it, and in how many of its executions that had happened since the
// one before. It stands where compiled code will stand and changes nothing.
#pragma once
#include <filesystem>
#include <memory>

class CKContext;

class script_notify_stats {
public:
    static const char *missing_function();              // asked first: one it has to recognise and has no name for, or null
    explicit script_notify_stats(CKContext *context);   // listens from now on, in the place of whoever did
    ~script_notify_stats();
    void before_frame();                                // scripts that are new, or were edited, are looked at (again)
    void write(const std::filesystem::path &file);      // JSON; hosts/tools/notify_census.py reads it

private:
    struct counter;
    std::unique_ptr<counter> counter_;
};
