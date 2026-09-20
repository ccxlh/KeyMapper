// 映射数据模型 + config.json 解析/序列化（纯 C++，可单元测试）
// 字段全部向后兼容：旧配置（仅 source_vk/target_vk/enabled）可直接读取
#pragma once
#include <windows.h>
#include <string>
#include <vector>
#include <algorithm>
#include "json.h"

// UTF-8 <-> UTF-16 转换（自包含，inline 避免与使用方冲突）
static inline std::wstring w_from_utf8(const char* s) {
    if (!s || !*s) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) return std::wstring();
    std::wstring w(n - 1, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, -1, &w[0], n);
    return w;
}

static inline std::string w_to_utf8(const wchar_t* s) {
    if (!s || !*s) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, s, -1, NULL, 0, NULL, NULL);
    if (n <= 0) return std::string();
    std::string r(n - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s, -1, &r[0], n, NULL, NULL);
    return r;
}

struct Mapping {
    int source_vk = 0;
    std::vector<int> source_mods;      // 源组合修饰键 vk（可空=单键）
    int target_vk = 0;
    std::vector<int> target_mods;      // 目标组合修饰键 vk（可空）
    bool target_is_program = false;    // 目标=打开程序
    std::wstring target_program;       // 程序路径（target_is_program 时）
    bool enabled = true;
};

// 从 JSON 文本解析映射列表（容错：非法条目过滤，坏字段忽略）
static std::vector<Mapping> parse_mappings_text(const std::string& text) {
    std::vector<Mapping> out;
    json::Value root;
    if (!json::parse(text, root) || root.type != json::Value::Object) return out;
    const json::Value* arr = root.get("mappings");
    if (!arr || arr->type != json::Value::Array) return out;
    for (const auto& m : arr->arr) {
        if (m.type != json::Value::Object) continue;
        const json::Value* s = m.get("source_vk");
        if (!s || s->type != json::Value::Number || !s->is_int()) continue;
        Mapping mp;
        mp.source_vk = s->as_int();

        // 目标类型：program 或 key
        const json::Value* tt = m.get("target_type");
        bool is_prog = tt && tt->type == json::Value::String && tt->str == "program";
        const json::Value* prog = m.get("target_program");
        if (is_prog) {
            if (!prog || prog->type != json::Value::String || prog->str.empty()) continue;
            mp.target_is_program = true;
            mp.target_program = w_from_utf8(prog->str.c_str());
        } else {
            const json::Value* t = m.get("target_vk");
            if (!t || t->type != json::Value::Number || !t->is_int()) continue;
            mp.target_vk = t->as_int();
        }

        // 组合修饰键（可选，坏字段忽略；升序保存与匹配逻辑一致）
        const json::Value* sm = m.get("source_mods");
        if (sm && sm->type == json::Value::Array) {
            for (const auto& e : sm->arr)
                if (e.type == json::Value::Number && e.is_int()) mp.source_mods.push_back(e.as_int());
            std::sort(mp.source_mods.begin(), mp.source_mods.end());
        }
        const json::Value* tm = m.get("target_mods");
        if (tm && tm->type == json::Value::Array) {
            for (const auto& e : tm->arr)
                if (e.type == json::Value::Number && e.is_int()) mp.target_mods.push_back(e.as_int());
            std::sort(mp.target_mods.begin(), mp.target_mods.end());
        }

        const json::Value* en = m.get("enabled");
        if (en && en->type == json::Value::Bool) mp.enabled = en->b;
        out.push_back(mp);
    }
    return out;
}

// 序列化为 JSON 文本（空字段省略，输出格式与旧版兼容）
static std::string stringify_mappings(const std::vector<Mapping>& mappings) {
    json::Value root = json::Value::make_object();
    root.set("version", json::Value::make_number(1));
    json::Value arr = json::Value::make_array();
    for (const auto& m : mappings) {
        json::Value item = json::Value::make_object();
        item.set("source_vk", json::Value::make_number(m.source_vk));
        if (!m.source_mods.empty()) {
            json::Value mods = json::Value::make_array();
            for (int v : m.source_mods) mods.arr.push_back(json::Value::make_number(v));
            item.set("source_mods", std::move(mods));
        }
        if (m.target_is_program) {
            item.set("target_type", json::Value::make_string("program"));
            item.set("target_program", json::Value::make_string(w_to_utf8(m.target_program.c_str())));
        } else {
            item.set("target_vk", json::Value::make_number(m.target_vk));
            if (!m.target_mods.empty()) {
                json::Value mods = json::Value::make_array();
                for (int v : m.target_mods) mods.arr.push_back(json::Value::make_number(v));
                item.set("target_mods", std::move(mods));
            }
        }
        item.set("enabled", json::Value::make_bool(m.enabled));
        arr.arr.push_back(std::move(item));
    }
    root.set("mappings", std::move(arr));
    return json::stringify(root, 2);
}
