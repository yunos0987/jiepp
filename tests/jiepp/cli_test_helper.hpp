#pragma once
// cli_test_helper.hpp -- Shared fixture for tests that run the real jiepp
// executable (JIEPP_EXE_PATH) as a child process, as opposed to calling
// jiepp_command() in-process (see jiepp_command_test_helper.hpp).

#include "test_helper.hpp"

#include <cstdlib>

// Path of the jiepp executable under test; empty when not configured.
inline fs::path jiepp_exe_path() {
#ifdef JIEPP_EXE_PATH
    return fs::path(JIEPP_EXE_PATH);
#else
    return fs::path(); // fallback: empty
#endif
}

// Base fixture: skips the test when the executable is missing, and gives each
// test a scratch directory `tmp_dir_` (named by the derived fixture, so that
// fixtures running in parallel processes do not share it) that is removed
// afterwards.
class CliRunnerTest : public JieppTest {
protected:
    explicit CliRunnerTest(std::string tmp_dir_name) : tmp_dir_name_(std::move(tmp_dir_name)) {}

    fs::path exe_ = jiepp_exe_path();
    fs::path tmp_dir_;

    void SetUp() override {
        JieppTest::SetUp();
        if (exe_.empty() || !fs::exists(exe_)) {
            GTEST_SKIP() << "jiepp executable not found: " << exe_;
        }
        tmp_dir_ = fs::temp_directory_path() / tmp_dir_name_;
        fs::create_directories(tmp_dir_);
    }

    void TearDown() override {
        if (!tmp_dir_.empty() && fs::exists(tmp_dir_)) {
            std::error_code ec;
            fs::remove_all(tmp_dir_, ec);
        }
        JieppTest::TearDown();
    }

    struct RunResult {
        int exit_code;
        std::string out;
        std::string err;
    };

    // Runs `exe_ args [<stdin_file] >stdout 2>stderr` through std::system, so
    // a real jiepp process (with its own default stack, not this test
    // binary's) is exercised.
    RunResult run(const std::string& args, const std::string& stdin_file = "") {
        fs::path out_f = tmp_dir_ / "stdout.txt";
        fs::path err_f = tmp_dir_ / "stderr.txt";

        std::string cmd;
#ifdef _WIN32
        // On Windows cmd.exe, wrap entire command in outer quotes
        // when the executable path is quoted.
        cmd = "\"\"" + exe_.generic_string() + "\" " + args;
        if (!stdin_file.empty())
            cmd += " <\"" + stdin_file + "\"";
        cmd += " >\"" + out_f.generic_string() + "\"";
        cmd += " 2>\"" + err_f.generic_string() + "\"";
        cmd += "\"";
#else
        cmd = "'" + exe_.generic_string() + "' " + args;
        if (!stdin_file.empty())
            cmd += " <'" + stdin_file + "'";
        cmd += " >'" + out_f.generic_string() + "'";
        cmd += " 2>'" + err_f.generic_string() + "'";
#endif

        int rc = std::system(cmd.c_str());
#ifndef _WIN32
        if (WIFEXITED(rc)) rc = WEXITSTATUS(rc);
#endif
        return {rc, read_file(out_f), read_file(err_f)};
    }

private:
    std::string tmp_dir_name_;
};
