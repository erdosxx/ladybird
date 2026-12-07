/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/ByteString.h>
#include <AK/StringBuilder.h>
#include <Hub/UserScripts.h>
#include <LibCore/Environment.h>
#include <LibCore/File.h>
#include <LibCore/StandardPaths.h>

namespace Hub {

static Vector<ByteString> user_script_paths()
{
    Vector<ByteString> paths;
    if (auto list = Core::Environment::get("LADYBIRD_USER_SCRIPTS"sv); list.has_value()) {
        list->for_each_split_view(':', SplitBehavior::Nothing, [&](StringView path) {
            paths.append(path);
        });
        return paths;
    }
    paths.append(ByteString::formatted("{}/ladybird/user.js", Core::StandardPaths::config_directory()));
    return paths;
}

String load_user_scripts(StringView prelude)
{
    StringBuilder builder;
    for (auto const& path : user_script_paths()) {
        auto file = Core::File::open(path, Core::File::OpenMode::Read);
        if (file.is_error())
            continue;
        auto contents = file.value()->read_until_eof();
        if (contents.is_error()) {
            dbgln("Could not read the user script {}: {}", path, contents.error());
            continue;
        }
        if (!Utf8View { StringView { contents.value() } }.validate()) {
            dbgln("The user script {} is not valid UTF-8", path);
            continue;
        }
        // NB: A newline ends the script before the closing brace, in case it ends in a line comment.
        builder.appendff("(function () {{\n{}\n}})();\n", StringView { contents.value() });
    }
    if (builder.is_empty())
        return {};
    return MUST(String::formatted("(function () {{\n{}\n{}}})();\n", prelude, builder.string_view()));
}

}
