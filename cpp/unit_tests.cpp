// 单元测试：钩子状态机 / JSON 配置 / 按键表
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <unordered_map>

#include "json.h"
#include "key_table.h"
#include "hook_logic.h"

static int g_fail = 0;
static int g_pass = 0;

#define CHECK(cond, name)                                                     \
    do {                                                                      \
        if (cond) {                                                           \
            g_pass++;                                                         \
        } else {                                                              \
            g_fail++;                                                         \
            printf("FAIL: %s (line %d)\n", name, __LINE__);                   \
        }                                                                     \
    } while (0)

// ---------- 测试 1：钩子状态机 ----------

struct Recorder {
    std::vector<std::pair<uint32_t, bool>> events;  // (vk, is_up)
};

static void record_inject(uint32_t vk, bool is_up, void* ctx) {
    ((Recorder*)ctx)->events.emplace_back(vk, is_up);
}

static void test_hook_basic() {
    // A(0x41) -> B(0x42)，普通键
    HookState st;
    std::unordered_map<uint32_t, uint32_t> m = {{0x41, 0x42}};
    st.set_mappings(m);
    Recorder r;
    // 按下
    bool consumed = st.handle(0x41, 0, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
                              MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r);
    CHECK(consumed == true, "basic down consumed");
    CHECK(r.events.size() == 1 && r.events[0] == std::make_pair((uint32_t)0x42, false),
          "basic down inject");
    // 自动重复
    st.handle(0x41, 0, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
              MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r);
    CHECK(r.events.size() == 2 && r.events[1] == std::make_pair((uint32_t)0x42, false),
          "basic repeat inject");
    // 释放
    st.handle(0x41, 0x80, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
              MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r);
    CHECK(r.events.size() == 3 && r.events[2] == std::make_pair((uint32_t)0x42, true),
          "basic up inject");
}

static void test_hook_modifier_refcount() {
    // 两个源按键都映射到左Shift(0xA0)
    HookState st;
    std::unordered_map<uint32_t, uint32_t> m = {{0x41, 0xA0}, {0x42, 0xA0}};
    st.set_mappings(m);
    Recorder r;
    // 按下 A -> 注入 Shift down
    st.handle(0x41, 0, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
              MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r);
    CHECK(r.events.size() == 1 && r.events[0] == std::make_pair((uint32_t)0xA0, false),
          "mod first down inject");
    // A 自动重复 -> 不注入
    st.handle(0x41, 0, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
              MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r);
    CHECK(r.events.size() == 1, "mod repeat no inject");
    // 按下 B -> 引用计数 2，不注入
    st.handle(0x42, 0, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
              MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r);
    CHECK(r.events.size() == 1, "mod second down no inject");
    // 释放 B -> 计数 1，不注入
    st.handle(0x42, 0x80, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
              MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r);
    CHECK(r.events.size() == 1, "mod second up no inject");
    // 释放 A -> 计数 0，注入 Shift up
    st.handle(0x41, 0x80, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
              MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r);
    CHECK(r.events.size() == 2 && r.events[1] == std::make_pair((uint32_t)0xA0, true),
          "mod last up inject");
}

static void test_hook_injected_skip() {
    HookState st;
    std::unordered_map<uint32_t, uint32_t> m = {{0x41, 0x42}};
    st.set_mappings(m);
    // 带自身标记（KEYMAPPER_INJECT_MAGIC）的注入事件：跳过（防递归）——不消费不注入
    {
        Recorder r;
        bool consumed = st.handle_full(0x41, 0x10, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
                                       MODIFIER_KEYS, MODIFIER_KEYS_COUNT,
                                       record_inject, nullptr, &r, KEYMAPPER_INJECT_MAGIC);
        CHECK(consumed == false && r.events.empty(), "self-injected (MAGIC) passes through");
    }
    // 无标记的注入事件（驱动/键鼠软件注入的媒体键等）：正常参与映射
    {
        Recorder r2;
        bool consumed = st.handle_full(0x41, 0x10, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
                                       MODIFIER_KEYS, MODIFIER_KEYS_COUNT,
                                       record_inject, nullptr, &r2, 0);
        CHECK(consumed == true && r2.events.size() == 1 && r2.events[0].first == 0x42,
              "other-injected keydown participates in mapping");
        bool up_consumed = st.handle_full(0x41, 0x90, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
                                          MODIFIER_KEYS, MODIFIER_KEYS_COUNT,
                                          record_inject, nullptr, &r2, 0);
        CHECK(up_consumed == true && r2.events.size() == 2 && r2.events[1].second == true,
              "other-injected keyup consumed");
    }
}

static void test_hook_unmapped() {
    HookState st;
    std::unordered_map<uint32_t, uint32_t> m = {{0x41, 0x42}};
    st.set_mappings(m);
    Recorder r;
    bool consumed = st.handle(0x43, 0, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
                              MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r);
    CHECK(consumed == false && r.events.empty(), "unmapped key passes through");
}

static void test_hook_reset() {
    HookState st;
    std::unordered_map<uint32_t, uint32_t> m = {{0x41, 0xA0}};
    st.set_mappings(m);
    Recorder r;
    st.handle(0x41, 0, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
              MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r);
    // 重新设置映射应清空状态
    st.set_mappings({});
    r.events.clear();
    // 此时 0x41 未映射，应放行
    bool consumed = st.handle(0x41, 0x80, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
                              MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r);
    CHECK(consumed == false && r.events.empty(), "set_mappings resets state");
}

static void test_hook_modifier_to_modifier_chain() {
    // 左Ctrl -> 左Alt
    HookState st;
    std::unordered_map<uint32_t, uint32_t> m = {{0xA2, 0xA4}};
    st.set_mappings(m);
    Recorder r;
    st.handle(0xA2, 0, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
              MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r);
    CHECK(r.events.size() == 1 && r.events[0] == std::make_pair((uint32_t)0xA4, false),
          "ctrl->alt down inject");
    st.handle(0xA2, 0, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
              MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r);
    CHECK(r.events.size() == 1, "ctrl->alt repeat no inject");
    st.handle(0xA2, 0x80, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
              MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r);
    CHECK(r.events.size() == 2 && r.events[1] == std::make_pair((uint32_t)0xA4, true),
          "ctrl->alt up inject");
}

static void test_hook_extended_flag_target() {
    // 映射到右Ctrl(0xA3，扩展键)，注入逻辑由生产代码处理扩展标志，
    // 这里仅验证状态机对扩展键的 down/up 序列正确
    HookState st;
    std::unordered_map<uint32_t, uint32_t> m = {{0x41, 0xA3}};
    st.set_mappings(m);
    Recorder r;
    st.handle(0x41, 0, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
              MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r);
    st.handle(0x41, 0x80, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
              MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r);
    CHECK(r.events.size() == 2 &&
              r.events[0] == std::make_pair((uint32_t)0xA3, false) &&
              r.events[1] == std::make_pair((uint32_t)0xA3, true),
          "extended modifier sequence");
}

// ---------- 测试 2：JSON ----------

static void test_json_parse_basic() {
    json::Value v;
    CHECK(json::parse("{\"version\":1,\"mappings\":[{\"source_vk\":65,\"target_vk\":66,\"enabled\":true}]}", v),
          "parse valid config");
    CHECK(v.type == json::Value::Object, "root is object");
    const json::Value* arr = v.get("mappings");
    CHECK(arr && arr->type == json::Value::Array && arr->arr.size() == 1, "mappings array");
    const json::Value& m = arr->arr[0];
    CHECK(m.get("source_vk") && m.get("source_vk")->as_int() == 65, "source_vk 65");
    CHECK(m.get("target_vk") && m.get("target_vk")->as_int() == 66, "target_vk 66");
    CHECK(m.get("enabled") && m.get("enabled")->b == true, "enabled true");
}

static void test_json_parse_malformed() {
    json::Value v;
    CHECK(!json::parse("{bad json", v), "malformed rejected");
    CHECK(!json::parse("", v), "empty rejected");
    CHECK(!json::parse("[]]", v), "trailing junk rejected");
}

static void test_json_parse_types() {
    json::Value v;
    CHECK(json::parse("  { \"a\" : [1, -2.5, true, false, null, \"x\\u0041\"], \"b\":{} } ", v),
          "parse complex");
    const json::Value* a = v.get("a");
    CHECK(a && a->arr.size() == 6, "array size 6");
    CHECK(a->arr[0].as_int() == 1 && a->arr[1].num == -2.5, "numbers");
    CHECK(a->arr[2].b == true && a->arr[3].b == false, "bools");
    CHECK(a->arr[4].type == json::Value::Null, "null");
    CHECK(a->arr[5].str == "xA", "unicode escape");
}

static void test_json_stringify() {
    json::Value v = json::Value::make_object();
    v.set("version", json::Value::make_number(1));
    json::Value arr = json::Value::make_array();
    json::Value item = json::Value::make_object();
    item.set("source_vk", json::Value::make_number(162));
    item.set("target_vk", json::Value::make_number(164));
    item.set("enabled", json::Value::make_bool(false));
    arr.arr.push_back(item);
    v.set("mappings", arr);
    std::string s = json::stringify(v, 2);
    json::Value back;
    CHECK(json::parse(s, back), "stringify round-trip parse");
    const json::Value* ma = back.get("mappings");
    CHECK(ma && ma->arr.size() == 1, "round-trip mappings");
    CHECK(ma->arr[0].get("source_vk")->as_int() == 162, "round-trip source");
    CHECK(ma->arr[0].get("enabled")->b == false, "round-trip enabled");
    // 整数不带小数点
    CHECK(s.find(".0") == std::string::npos, "no float dot for ints");
}

// ---------- 测试 3：按键表 ----------

static void test_key_table() {
    CHECK(KEY_NAMES_COUNT > 140, "key names count");
    // 每个下拉框名称都能反查 VK
    for (size_t i = 0; i < COMBO_NAMES_COUNT; i++) {
        uint32_t vk = key_vk(COMBO_NAMES[i]);
        CHECK(vk != 0, "combo name has vk");
    }
    // 每个名称双向一致
    for (size_t i = 0; i < KEY_NAMES_COUNT; i++) {
        const char* name = key_name(KEY_NAMES[i].vk);
        CHECK(name && std::strcmp(name, KEY_NAMES[i].name) == 0, "name<->vk round trip");
        CHECK(key_vk(name) == KEY_NAMES[i].vk, "vk<->name round trip");
    }
    // 无重复名称
    for (size_t i = 0; i < KEY_NAMES_COUNT; i++)
        for (size_t j = i + 1; j < KEY_NAMES_COUNT; j++)
            CHECK(std::strcmp(KEY_NAMES[i].name, KEY_NAMES[j].name) != 0, "no dup names");
    // 关键键存在
    CHECK(key_vk("左Ctrl") == 0xA2, "左Ctrl=0xA2");
    CHECK(key_vk("A") == 0x41, "A=0x41");
    CHECK(key_vk("F13") == 0x7C, "F13=0x7C");
    CHECK(key_name(0xA0) && std::strcmp(key_name(0xA0), "左Shift") == 0, "0xA0=左Shift");
    // 扩展键/修饰键表
    CHECK(vk_in(EXTENDED_KEYS, EXTENDED_KEYS_COUNT, 0xA3), "RCONTROL extended");
    CHECK(vk_in(EXTENDED_KEYS, EXTENDED_KEYS_COUNT, 0x2E), "DELETE extended");
    CHECK(vk_in(MODIFIER_KEYS, MODIFIER_KEYS_COUNT, 0xA0), "LSHIFT modifier");
    CHECK(!vk_in(EXTENDED_KEYS, EXTENDED_KEYS_COUNT, 0x41), "A not extended");
    // 未知 VK 返回 nullptr
    CHECK(key_name(0xFF) == nullptr, "unknown vk -> null");
}

// ---------- 测试 4：配置加载容错（与 ConfigManager 行为一致） ----------

#include "mapping.h"

static void test_config_tolerance() {
    // 根不是对象 -> 空
    CHECK(parse_mappings_text("[1,2,3]").empty(), "root not object -> empty");
    CHECK(parse_mappings_text("garbage").empty(), "garbage -> empty");
    CHECK(parse_mappings_text("").empty(), "empty -> empty");
    // mappings 不是数组 -> 空
    CHECK(parse_mappings_text("{\"mappings\": 5}").empty(), "mappings not array -> empty");
    // 过滤缺字段/类型错误的条目，保留有效条目
    std::string t = "{\"mappings\":["
                    "{\"source_vk\":65,\"target_vk\":66,\"enabled\":true},"
                    "{\"source_vk\":\"x\",\"target_vk\":66},"
                    "{\"target_vk\":66},"
                    "{\"source_vk\":65},"
                    "{\"source_vk\":1.5,\"target_vk\":2},"
                    "\"not-an-object\""
                    "]}";
    auto v = parse_mappings_text(t);
    CHECK(v.size() == 1, "filter invalid entries");
    CHECK(v[0].source_vk == 65 && v[0].target_vk == 66 && v[0].enabled == true, "valid entry kept");
    // enabled 缺省为 true
    auto v2 = parse_mappings_text("{\"mappings\":[{\"source_vk\":65,\"target_vk\":66}]}");
    CHECK(v2.size() == 1 && v2[0].enabled == true, "enabled defaults true");
    // enabled=false 生效
    auto v3 = parse_mappings_text("{\"mappings\":[{\"source_vk\":65,\"target_vk\":66,\"enabled\":false}]}");
    CHECK(v3.size() == 1 && v3[0].enabled == false, "enabled false honored");
}

// ---------- 测试 5：组合键状态机 ----------

static ActionMapping combo_action(std::vector<uint32_t> src_mods, uint32_t src_vk,
                                  uint32_t tgt_vk, std::vector<uint32_t> tgt_mods = {}) {
    ActionMapping a;
    a.src_mods = std::move(src_mods);
    a.src_vk = src_vk;
    a.tgt_vk = tgt_vk;
    a.tgt_mods = std::move(tgt_mods);
    return a;
}

static void test_hook_combo_basic() {
    // 左Ctrl(0xA2)+K(0x4B) -> X(0x58)
    HookState st;
    st.set_mappings_actions({combo_action({0xA2}, 0x4B, 0x58)});
    Recorder r;
    // 按 Ctrl（未命中，透传）
    CHECK(st.handle(0xA2, 0, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
                    MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r) == false,
          "combo mod down passes through");
    CHECK(r.events.empty(), "combo mod no inject");
    // 按 K（命中组合，注入 X down）
    CHECK(st.handle(0x4B, 0, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
                    MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r) == true,
          "combo main down consumed");
    CHECK(r.events.size() == 1 && r.events[0] == std::make_pair((uint32_t)0x58, false),
          "combo inject target");
    // K 自动重复：拦截且重复注入目标主键（按住连发，与单键行为一致）
    CHECK(st.handle(0x4B, 0, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
                    MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r) == true,
          "combo repeat consumed");
    CHECK(r.events.size() == 2 && r.events[1] == std::make_pair((uint32_t)0x58, false),
          "combo repeat re-inject target");
    // 松开 K：释放注入
    CHECK(st.handle(0x4B, 0x80, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
                    MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r) == true,
          "combo main up consumed");
    CHECK(r.events.size() == 3 && r.events[2] == std::make_pair((uint32_t)0x58, true),
          "combo release inject");
    // 松开 Ctrl：透传
    CHECK(st.handle(0xA2, 0x80, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
                    MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r) == false,
          "combo mod up passes through");
}

static void test_hook_combo_mod_first_release() {
    // 先松开修饰键 Ctrl：组合提前结束并释放注入
    HookState st;
    st.set_mappings_actions({combo_action({0xA2}, 0x4B, 0x58)});
    Recorder r;
    st.handle(0xA2, 0, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
              MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r);
    st.handle(0x4B, 0, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
              MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r);
    CHECK(r.events.size() == 1, "mod-first: target down injected");
    // 松 Ctrl -> 释放注入
    CHECK(st.handle(0xA2, 0x80, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
                    MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r) == false,
          "mod-first: ctrl up passes through");
    CHECK(r.events.size() == 2 && r.events[1] == std::make_pair((uint32_t)0x58, true),
          "mod-first: target released");
    // 松 K -> 已无激活，透传
    CHECK(st.handle(0x4B, 0x80, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
                    MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r) == false,
          "mod-first: main up passes through");
}

static void test_hook_combo_to_combo() {
    // 左Ctrl(0xA2)+K -> 左Ctrl+左Alt(0xA4)+J(0x4A)：重叠修饰键 Ctrl 不重复注入
    HookState st;
    st.set_mappings_actions({combo_action({0xA2}, 0x4B, 0x4A, {0xA2, 0xA4})});
    Recorder r;
    st.handle(0xA2, 0, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
              MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r);  // Ctrl down（透传）
    st.handle(0x4B, 0, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
              MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r);  // K 命中
    // 注入：Alt down + J down（Ctrl 已按住跳过）
    CHECK(r.events.size() == 2 &&
          r.events[0] == std::make_pair((uint32_t)0xA4, false) &&
          r.events[1] == std::make_pair((uint32_t)0x4A, false),
          "combo-to-combo inject alt+j only");
    // 松开 K -> 释放 Alt up + J up
    st.handle(0x4B, 0x80, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
              MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r);
    CHECK(r.events.size() == 4 &&
          r.events[2] == std::make_pair((uint32_t)0xA4, true) &&
          r.events[3] == std::make_pair((uint32_t)0x4A, true),
          "combo-to-combo release alt+j");
}

static void test_hook_combo_vs_single() {
    // 同主键 K：Ctrl+K -> X；单独 K -> Y
    HookState st;
    st.set_mappings_actions({combo_action({0xA2}, 0x4B, 0x58), combo_action({}, 0x4B, 0x59)});
    Recorder r;
    // 单独 K
    CHECK(st.handle(0x4B, 0, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
                    MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r) == true,
          "vs-single: plain K consumed");
    CHECK(r.events.size() == 1 && r.events[0] == std::make_pair((uint32_t)0x59, false),
          "vs-single: plain K -> Y");
    st.handle(0x4B, 0x80, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
              MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r);
    // Ctrl+K
    st.handle(0xA2, 0, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
              MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r);
    st.handle(0x4B, 0, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
              MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r);
    CHECK(r.events.size() == 3 && r.events[2] == std::make_pair((uint32_t)0x58, false),
          "vs-single: Ctrl+K -> X");
    // Ctrl+Alt+K（多一个修饰键）-> 不匹配，透传
    st.handle(0xA4, 0, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
              MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r);
    CHECK(st.handle(0x4B, 0, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
                    MODIFIER_KEYS, MODIFIER_KEYS_COUNT, record_inject, &r) == false,
          "vs-single: Ctrl+Alt+K passes through");
    CHECK(r.events.size() == 3, "vs-single: no extra inject");
}

static void test_hook_program_action() {
    // 组合命中 -> 打开程序（仅触发一次，重复按下不重复触发）
    struct BothRecorder {
        Recorder inj;
        std::vector<int> prog;
    };
    struct Ctx {
        static void inject(uint32_t vk, bool up, void* c) {
            ((BothRecorder*)c)->inj.events.emplace_back(vk, up);
        }
        static void program(int id, void* c) { ((BothRecorder*)c)->prog.push_back(id); }
    };
    HookState st;
    st.set_mappings_actions({combo_action({0xA2}, 0x4B, 0)});
    st.mappings[0].is_program = true;
    st.mappings[0].program_id = 7;
    BothRecorder r;
    st.handle_full(0xA2, 0, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
                   MODIFIER_KEYS, MODIFIER_KEYS_COUNT, Ctx::inject, Ctx::program, &r);
    bool consumed = st.handle_full(0x4B, 0, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
                                   MODIFIER_KEYS, MODIFIER_KEYS_COUNT,
                                   Ctx::inject, Ctx::program, &r);
    CHECK(consumed == true, "program: combo consumed");
    CHECK(r.prog.size() == 1 && r.prog[0] == 7, "program: action fired once");
    // 自动重复 -> 拦截但不重复触发
    st.handle_full(0x4B, 0, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
                   MODIFIER_KEYS, MODIFIER_KEYS_COUNT, Ctx::inject, Ctx::program, &r);
    CHECK(r.prog.size() == 1, "program: no re-fire on repeat");
    // 松开 -> 再次按下可重新触发
    st.handle_full(0x4B, 0x80, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
                   MODIFIER_KEYS, MODIFIER_KEYS_COUNT, Ctx::inject, Ctx::program, &r);
    st.handle_full(0x4B, 0, EXTENDED_KEYS, EXTENDED_KEYS_COUNT,
                   MODIFIER_KEYS, MODIFIER_KEYS_COUNT, Ctx::inject, Ctx::program, &r);
    CHECK(r.prog.size() == 2, "program: re-fire after release");
}

// ---------- 测试 6：配置新字段 ----------

static void test_config_new_fields() {
    // 组合键映射（source_mods）
    auto v = parse_mappings_text("{\"mappings\":[{\"source_vk\":75,\"source_mods\":[162,160],"
                                 "\"target_vk\":66,\"enabled\":true}]}");
    CHECK(v.size() == 1, "cfg: combo entry parsed");
    CHECK(v[0].source_mods.size() == 2 && v[0].source_mods[0] == 160 && v[0].source_mods[1] == 162,
          "cfg: source_mods as written");
    // 打开程序
    auto v2 = parse_mappings_text("{\"mappings\":[{\"source_vk\":135,"
                                  "\"target_type\":\"program\",\"target_program\":\"C:\\\\x\\\\a.exe\"}]}");
    CHECK(v2.size() == 1 && v2[0].target_is_program &&
          v2[0].target_program == L"C:\\x\\a.exe", "cfg: program entry parsed");
    // program 缺路径 -> 丢弃
    CHECK(parse_mappings_text("{\"mappings\":[{\"source_vk\":135,\"target_type\":\"program\"}]}")
              .empty(),
          "cfg: program without path dropped");
    // target_mods
    auto v3 = parse_mappings_text("{\"mappings\":[{\"source_vk\":65,\"target_vk\":75,\"target_mods\":[17]}]}");
    CHECK(v3.size() == 1 && v3[0].target_mods.size() == 1 && v3[0].target_mods[0] == 17,
          "cfg: target_mods parsed");
    // 坏类型字段忽略
    auto v4 = parse_mappings_text("{\"mappings\":[{\"source_vk\":65,\"source_mods\":\"x\","
                                  "\"target_vk\":66,\"target_mods\":[1.5]}]}");
    CHECK(v4.size() == 1 && v4[0].source_mods.empty() && v4[0].target_mods.empty(),
          "cfg: bad mods fields ignored");
    // 序列化往返
    std::vector<Mapping> ms;
    Mapping m;
    m.source_vk = 75;
    m.source_mods = {160, 162};
    m.target_vk = 66;
    m.enabled = true;
    ms.push_back(m);
    Mapping p;
    p.source_vk = 135;
    p.target_is_program = true;
    p.target_program = L"D:\\tools\\app.exe";
    p.enabled = true;
    ms.push_back(p);
    auto text = stringify_mappings(ms);
    auto back = parse_mappings_text(text);
    CHECK(back.size() == 2, "cfg: roundtrip count");
    CHECK(back[0].source_vk == 75 && back[0].source_mods.size() == 2 &&
          back[0].target_vk == 66, "cfg: roundtrip combo");
    CHECK(back[1].target_is_program && back[1].target_program == L"D:\\tools\\app.exe",
          "cfg: roundtrip program");
    // 旧格式兼容
    auto old = parse_mappings_text("{\"mappings\":[{\"source_vk\":65,\"target_vk\":66,\"enabled\":true}]}");
    CHECK(old.size() == 1 && old[0].source_mods.empty() && !old[0].target_is_program,
          "cfg: legacy format compatible");
}

// ---------- 测试 4：注册表设置（自启 / 日志模式） ----------

#include "reg_settings.h"
#include <cstdio>

static void test_reg_generic() {
    // 用临时键测试泛型读写删，不污染真实设置
    wchar_t key[128];
    wsprintfW(key, L"Software\\KeyMapper_UnitTest_%lu", GetCurrentProcessId());
    RegDeleteKeyW(HKEY_CURRENT_USER, key);  // 清理残留

    // SZ 往返
    std::wstring s;
    CHECK(!reg_get_sz(HKEY_CURRENT_USER, key, L"Run", s), "reg: sz absent initially");
    CHECK(reg_set_sz(HKEY_CURRENT_USER, key, L"Run", L"\"C:\\x\\KeyMapper.exe\""),
          "reg: set sz");
    CHECK(reg_get_sz(HKEY_CURRENT_USER, key, L"Run", s) &&
              s == L"\"C:\\x\\KeyMapper.exe\"",
          "reg: get sz roundtrip");
    CHECK(reg_delete_value(HKEY_CURRENT_USER, key, L"Run"), "reg: delete sz");
    CHECK(!reg_get_sz(HKEY_CURRENT_USER, key, L"Run", s), "reg: sz gone after delete");
    // 删除不存在的值应幂等成功
    CHECK(reg_delete_value(HKEY_CURRENT_USER, key, L"Run"), "reg: delete absent is idempotent");

    // DWORD 往返
    DWORD v = 99;
    CHECK(!reg_get_dword(HKEY_CURRENT_USER, key, L"Log", v, 0) && v == 0,
          "reg: dword absent -> default");
    CHECK(reg_set_dword(HKEY_CURRENT_USER, key, L"Log", 1), "reg: set dword");
    CHECK(reg_get_dword(HKEY_CURRENT_USER, key, L"Log", v, 0) && v == 1,
          "reg: get dword roundtrip");
    CHECK(reg_set_dword(HKEY_CURRENT_USER, key, L"Log", 0), "reg: set dword 0");
    CHECK(reg_get_dword(HKEY_CURRENT_USER, key, L"Log", v, 0) && v == 0,
          "reg: dword 0 roundtrip");

    RegDeleteKeyW(HKEY_CURRENT_USER, key);  // 清理测试键
}

static void test_reg_business() {
    // 业务函数操作真实键，测试前后备份/恢复，避免破坏用户设置
    std::wstring bak_run;
    bool had_run = reg_get_sz(HKEY_CURRENT_USER, RUN_KEY_PATH, RUN_VALUE_NAME, bak_run);
    DWORD bak_log = 0;
    bool had_log = reg_get_dword(HKEY_CURRENT_USER, APP_SETTINGS_KEY, LOG_VALUE_NAME,
                                 bak_log, 0);

    // autostart 往返
    CHECK(!autostart_get(NULL), "autostart: off initially");
    CHECK(autostart_set(true), "autostart: set on");
    std::wstring got;
    CHECK(autostart_get(&got), "autostart: get after set");
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    std::wstring expect = L"\"" + std::wstring(exe) + L"\"";
    CHECK(got == expect, "autostart: value is quoted current exe path");
    CHECK(autostart_set(false), "autostart: set off");
    CHECK(!autostart_get(NULL), "autostart: off after unset");

    // selfcheck：错误路径 -> 更新为当前 exe（保持自启意图）
    reg_set_sz(HKEY_CURRENT_USER, RUN_KEY_PATH, RUN_VALUE_NAME, L"\"C:\\stale\\Old.exe\"");
    autostart_selfcheck();
    std::wstring after;
    reg_get_sz(HKEY_CURRENT_USER, RUN_KEY_PATH, RUN_VALUE_NAME, after);
    CHECK(after == expect, "autostart: selfcheck repairs stale path");
    // selfcheck：一致时不动
    autostart_selfcheck();
    reg_get_sz(HKEY_CURRENT_USER, RUN_KEY_PATH, RUN_VALUE_NAME, after);
    CHECK(after == expect, "autostart: selfcheck keeps matching path");
    // 清理
    reg_delete_value(HKEY_CURRENT_USER, RUN_KEY_PATH, RUN_VALUE_NAME);
    CHECK(!autostart_get(NULL), "autostart: cleaned after selfcheck test");

    // log_mode 往返
    CHECK(!log_mode_get(), "logmode: off initially");
    CHECK(log_mode_set(true), "logmode: set on");
    CHECK(log_mode_get(), "logmode: get on");
    CHECK(log_mode_set(false), "logmode: set off");
    CHECK(!log_mode_get(), "logmode: get off");

    // 恢复用户原值
    if (had_run) reg_set_sz(HKEY_CURRENT_USER, RUN_KEY_PATH, RUN_VALUE_NAME, bak_run);
    else reg_delete_value(HKEY_CURRENT_USER, RUN_KEY_PATH, RUN_VALUE_NAME);
    if (had_log) reg_set_dword(HKEY_CURRENT_USER, APP_SETTINGS_KEY, LOG_VALUE_NAME, bak_log);
    else reg_delete_value(HKEY_CURRENT_USER, APP_SETTINGS_KEY, LOG_VALUE_NAME);
}

// ---------- 主入口 ----------

int main() {
    test_hook_basic();
    test_hook_modifier_refcount();
    test_hook_injected_skip();
    test_hook_unmapped();
    test_hook_reset();
    test_hook_modifier_to_modifier_chain();
    test_hook_extended_flag_target();
    test_hook_combo_basic();
    test_hook_combo_mod_first_release();
    test_hook_combo_to_combo();
    test_hook_combo_vs_single();
    test_hook_program_action();

    test_json_parse_basic();
    test_json_parse_malformed();
    test_json_parse_types();
    test_json_stringify();

    test_key_table();
    test_config_tolerance();
    test_config_new_fields();
    test_reg_generic();
    test_reg_business();

    printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
