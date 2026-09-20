// 按键映射状态机（纯逻辑，可单元测试；注入/程序动作通过回调解耦）
// v3：支持组合键（修饰键+主键）匹配、组合键注入输出、打开程序动作、
//     多源同时激活、目标修饰键引用计数（与 v1 单键语义完全兼容）
#pragma once
#include <cstdint>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <algorithm>

// 一条映射动作
struct ActionMapping {
    std::vector<uint32_t> src_mods;  // 源组合的修饰键（比较时按升序）
    uint32_t src_vk = 0;             // 源主键（也允许修饰键本身作为单键源）
    std::vector<uint32_t> tgt_mods;  // 目标组合的修饰键（可空）
    uint32_t tgt_vk = 0;             // 目标主键
    bool is_program = false;         // true=打开程序动作（忽略 tgt_mods/tgt_vk）
    int program_id = -1;             // 程序动作 id（由 UI 层映射到路径）
};

// 自身注入标记：写入 SendInput 的 dwExtraInfo。
// 防递归只应跳过"自己注入"的事件（LLKHF_INJECTED=0x10）；
// 系统/驱动/其他键鼠软件注入的真实按键（如部分机器上媒体键走注入路径）
// 也必须参与映射，否则这些键的映射会全部失效。
static const uintptr_t KEYMAPPER_INJECT_MAGIC = 0x4B4D4B4DULL;  // 'KMKM'

struct HookState {
    std::vector<ActionMapping> mappings;
    // 当前按住的键（真实事件）
    std::unordered_set<uint32_t> pressed;
    // 激活中的源主键 -> 该映射注入的目标键集合
    struct ActiveEntry {
        int idx = -1;
        std::unordered_set<uint32_t> keys;
    };
    std::unordered_map<uint32_t, ActiveEntry> active_srcs;
    // 目标修饰键的引用计数（多个激活共享同一目标修饰键时只注入一次 down）
    std::unordered_map<uint32_t, int> mod_count;

    // 旧接口：单键映射表（兼容历史调用）
    void set_mappings(const std::unordered_map<uint32_t, uint32_t>& m) {
        std::vector<ActionMapping> v;
        for (const auto& kv : m) {
            ActionMapping a;
            a.src_vk = kv.first;
            a.tgt_vk = kv.second;
            v.push_back(a);
        }
        set_mappings_actions(std::move(v));
    }

    void set_mappings_actions(std::vector<ActionMapping> m) {
        mappings = std::move(m);
        pressed.clear();
        active_srcs.clear();
        mod_count.clear();
    }

    static bool is_mod(uint32_t vk, const uint32_t* mod_keys, size_t mod_n) {
        for (size_t i = 0; i < mod_n; i++)
            if (mod_keys[i] == vk) return true;
        return false;
    }

    static bool in_vec(const std::vector<uint32_t>& v, uint32_t k) {
        return std::find(v.begin(), v.end(), k) != v.end();
    }

    // 当前按住的所有修饰键（升序；排除 exclude，因为当前键不能算作自己的修饰键）
    std::vector<uint32_t> held_mods(const uint32_t* mod_keys, size_t mod_n,
                                    uint32_t exclude) const {
        std::vector<uint32_t> v;
        for (uint32_t p : pressed)
            if (p != exclude && is_mod(p, mod_keys, mod_n)) v.push_back(p);
        std::sort(v.begin(), v.end());
        return v;
    }

    // 查找与 (当前修饰键集合 + vk) 匹配的映射；-1=无
    int find_mapping(uint32_t vk, const uint32_t* mod_keys, size_t mod_n) const {
        std::vector<uint32_t> hm = held_mods(mod_keys, mod_n, vk);
        for (size_t i = 0; i < mappings.size(); i++) {
            std::vector<uint32_t> sm = mappings[i].src_mods;
            std::sort(sm.begin(), sm.end());
            if (mappings[i].src_vk == vk && sm == hm) return (int)i;
        }
        return -1;
    }

    // 注入目标键（带引用计数管理），记录到激活条目
    void inject_target(uint32_t k, ActiveEntry& entry, bool k_is_mod,
                       const uint32_t* mod_keys, size_t mod_n,
                       void (*inject)(uint32_t, bool, void*), void* ctx) {
        if (k_is_mod) {
            auto it = mod_count.find(k);
            if (it == mod_count.end() || it->second <= 0) inject(k, false, ctx);
            mod_count[k]++;
        } else {
            inject(k, false, ctx);
        }
        entry.keys.insert(k);
    }

    // 释放一个激活条目（引用计数递减，归零才发 keyup）
    void release_entry(ActiveEntry& entry,
                       const uint32_t* mod_keys, size_t mod_n,
                       void (*inject)(uint32_t, bool, void*), void* ctx) {
        for (uint32_t k : entry.keys) {
            if (is_mod(k, mod_keys, mod_n)) {
                auto it = mod_count.find(k);
                if (it != mod_count.end()) {
                    it->second--;
                    if (it->second <= 0) {
                        mod_count.erase(it);
                        inject(k, true, ctx);
                    }
                }
            } else {
                inject(k, true, ctx);
            }
        }
        entry.keys.clear();
    }

    // 处理一次按键事件。
    // flags 取 LLKHF_*：0x10=INJECTED, 0x80=UP
    // inject(vk, is_up, ctx)：注入回调；run_program(id, ctx)：打开程序回调（可为 null）
    // 返回 true 表示事件已被消费（拦截原始按键），false 则放行
    bool handle(uint32_t vk, uint32_t flags,
                const uint32_t* ext_keys, size_t ext_n,
                const uint32_t* mod_keys, size_t mod_n,
                void (*inject)(uint32_t vk, bool is_up, void* ctx), void* ctx) {
        return handle_full(vk, flags, ext_keys, ext_n, mod_keys, mod_n,
                           inject, nullptr, ctx);
    }

    bool handle_full(uint32_t vk, uint32_t flags,
                     const uint32_t* ext_keys, size_t ext_n,
                     const uint32_t* mod_keys, size_t mod_n,
                     void (*inject)(uint32_t vk, bool is_up, void* ctx),
                     void (*run_program)(int id, void* ctx),
                     void* ctx, uintptr_t extra = 0) {
        (void)ext_keys; (void)ext_n;
        // 仅跳过"自己注入"的事件（extra 带 KEYMAPPER_INJECT_MAGIC）以防递归；
        // 其他注入事件（驱动/键鼠软件注入的媒体键等）正常参与映射
        if ((flags & 0x10) && extra == KEYMAPPER_INJECT_MAGIC) return false;
        bool is_up = (flags & 0x80) != 0;

        if (is_up) {
            pressed.erase(vk);
            // 1) 释放"源主键"对应的激活
            auto it = active_srcs.find(vk);
            if (it != active_srcs.end()) {
                release_entry(it->second, mod_keys, mod_n, inject, ctx);
                active_srcs.erase(it);
                return true;  // 源主键 keyup 被拦截
            }
            // 2) 若 vk 是某激活映射的源修饰键 -> 该组合结束，释放激活（修饰键 keyup 透传）
            bool released = false;
            for (auto& kv : active_srcs) {
                const ActionMapping& m = mappings[(size_t)kv.second.idx];
                if (in_vec(m.src_mods, vk)) {
                    release_entry(kv.second, mod_keys, mod_n, inject, ctx);
                    kv.second.keys.clear();
                    kv.second.idx = -1;
                    released = true;
                }
            }
            if (released) {
                for (auto it2 = active_srcs.begin(); it2 != active_srcs.end();) {
                    if (it2->second.idx < 0) it2 = active_srcs.erase(it2);
                    else ++it2;
                }
            }
            return false;  // 修饰键 keyup 透传
        }

        // keydown
        pressed.insert(vk);
        int idx = find_mapping(vk, mod_keys, mod_n);
        if (idx < 0) return false;  // 未命中：放行
        auto a = active_srcs.find(vk);
        if (a != active_srcs.end()) {
            // 自动重复：拦截；键目标且目标主键非修饰 -> 重复注入主键（与 v1 一致）
            const ActionMapping& m = mappings[(size_t)idx];
            if (!m.is_program && m.tgt_vk && !is_mod(m.tgt_vk, mod_keys, mod_n))
                inject(m.tgt_vk, false, ctx);
            return true;
        }
        const ActionMapping& m = mappings[(size_t)idx];
        ActiveEntry entry;
        entry.idx = idx;
        if (m.is_program) {
            if (run_program) run_program(m.program_id, ctx);
        } else {
            // 注入目标组合：已按住的修饰键（与源重叠）不重复注入
            for (uint32_t tm : m.tgt_mods) {
                if (pressed.count(tm)) continue;
                inject_target(tm, entry, true, mod_keys, mod_n, inject, ctx);
            }
            if (m.tgt_vk)
                inject_target(m.tgt_vk, entry, is_mod(m.tgt_vk, mod_keys, mod_n),
                              mod_keys, mod_n, inject, ctx);
        }
        active_srcs[vk] = std::move(entry);
        return true;
    }
};
