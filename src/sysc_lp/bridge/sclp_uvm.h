/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

  sclp_uvm.h -- Zero-coupling UVM-SystemC RAL power-domain & retention bridge.
                Auto-discovers uvm_reg_block::get_root_blocks() when <uvm> is
                included prior to <systemc-lp>.

 *****************************************************************************/

#include "sysc_lp/kernel/sclp_simcontext.h"
#include "sysc_lp/utils/sclp_report_ids.h"

#if defined(UVM_INCLUDED) && !defined(SCLP_DISABLE) && !defined(SCLP_BRIDGE_UVM_ACTIVATED_)
#define SCLP_BRIDGE_UVM_ACTIVATED_ 1

#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

namespace sc_lp {
namespace bridge {

class sclp_uvm_reg_guard_cb : public uvm::uvm_reg_cbs {
public:
    bool*       corrupt_unread_flag = nullptr;
    std::string domain_name;

    explicit sclp_uvm_reg_guard_cb(const std::string& name = "sclp_uvm_reg_guard_cb")
      : uvm::uvm_reg_cbs(name) {}

    void post_write(uvm::uvm_reg_item* rw) override {
        if (!rw || rw->status != uvm::UVM_IS_OK) return;
        // A successful write while powered ON re-initializes the register cleanly
        if (corrupt_unread_flag &&
            sclp_simcontext::instance().get_domain_simstate(domain_name) == simstate_e::NORMAL)
        {
            *corrupt_unread_flag = false;
        }
    }

    void post_read(uvm::uvm_reg_item* rw) override {
        if (!rw || rw->status != uvm::UVM_IS_OK) return;
        if (!corrupt_unread_flag || !(*corrupt_unread_flag)) return;
        auto* rg = dynamic_cast<uvm::uvm_reg*>(rw->element);
        std::ostringstream oss;
        oss << "Register '" << (rg ? rg->get_full_name() : std::string("<reg>"))
            << "' in power domain '" << domain_name
            << "' was read after cold power-collapse without retention restore or re-initialization";
        SC_REPORT_ERROR(SCLP_ID_RAL_CORRUPT_, oss.str().c_str());
    }
};

struct sclp_uvm_ral_manager {
    struct reg_entry {
        uvm::uvm_reg*                            reg                = nullptr;
        std::string                              hdl_path;
        std::string                              domain;
        bool                                     is_retained        = false;
        bool                                     corrupt_uninit     = false;
        uvm::uvm_reg_data_t                      saved_mirror       = 0;
        bool                                     has_saved_mirror   = false;
        std::shared_ptr<sclp_uvm_reg_guard_cb>   cb;
    };

    std::vector<std::unique_ptr<reg_entry>> entries;

    void clear_corrupt_on_reset(const std::string& domain_name) {
        for (auto& e : entries) {
            if (e->domain == domain_name) {
                e->corrupt_uninit = false;
            }
        }
    }

    void unregister_callbacks() {
        if (entries.empty()) return;
        std::unordered_set<const uvm::uvm_reg*> live_regs;
        std::vector<uvm::uvm_reg_block*> roots;
        uvm::uvm_reg_block::get_root_blocks(roots);
        for (auto* blk : roots) {
            if (!blk) continue;
            std::vector<uvm::uvm_reg*> regs;
            blk->get_registers(regs, uvm::UVM_HIER);
            for (auto* r : regs) {
                if (r) live_regs.insert(r);
            }
        }
        for (auto& e : entries) {
            if (e && e->reg && e->cb && live_regs.count(e->reg) > 0) {
                uvm::uvm_reg_cb::do_delete(e->reg, e->cb.get());
            }
        }
        entries.clear();
    }

    ~sclp_uvm_ral_manager() {
        unregister_callbacks();
    }

    static sclp_uvm_ral_manager& instance() {
        static sclp_uvm_ral_manager mgr;
        return mgr;
    }

private:
    sclp_uvm_ral_manager() {
        auto& ctx = sclp_simcontext::instance();

        ctx.add_persistent_reset_hook([this](sclp_simcontext&) {
            unregister_callbacks();
        });

        ctx.add_persistent_elaboration_hook([this](sclp_simcontext& c) {
            unregister_callbacks();
            if (!c.is_enabled()) return;

            std::vector<uvm::uvm_reg_block*> roots;
            uvm::uvm_reg_block::get_root_blocks(roots);

            for (auto* blk : roots) {
                if (!blk) continue;
                std::vector<uvm::uvm_reg*> regs;
                blk->get_registers(regs, uvm::UVM_HIER);
                for (auto* r : regs) {
                    if (!r) continue;
                    std::vector<uvm::uvm_hdl_path_concat> paths;
                    r->get_full_hdl_path(paths);
                    std::string resolved_path;
                    if (!paths.empty() && !paths[0].slices.empty()) {
                        resolved_path = paths[0].slices[0].path;
                    } else {
                        resolved_path = r->get_full_name();
                    }

                    const std::string dom = c.find_domain_for_path(resolved_path);
                    if (dom.empty()) continue;

                    auto ent         = std::make_unique<reg_entry>();
                    ent->reg         = r;
                    ent->hdl_path    = resolved_path;
                    ent->domain      = dom;
                    ent->is_retained = c.is_element_retained(resolved_path);
                    ent->cb          = std::make_shared<sclp_uvm_reg_guard_cb>(
                        "sclp_cb_" + r->get_name());
                    ent->cb->corrupt_unread_flag = &ent->corrupt_uninit;
                    ent->cb->domain_name         = dom;
                    uvm::uvm_reg_cb::add(r, ent->cb.get());
                    entries.push_back(std::move(ent));
                }
            }
        });

        ctx.add_persistent_domain_observer([this](const sclp_runtime_domain& dom, domain_event_e ev) {
            for (auto& e : entries) {
                if (e->domain != dom.name || !e->reg) continue;

                switch (ev) {
                case domain_event_e::RETENTION_SAVE:
                    if (e->is_retained) {
                        e->saved_mirror     = e->reg->get_mirrored_value();
                        e->has_saved_mirror = true;
                    }
                    break;

                case domain_event_e::ENTER_CORRUPT:
                    e->corrupt_uninit = true;
                    break;

                case domain_event_e::EXIT_CORRUPT:
                    if (!e->is_retained && e->reg->has_reset("HARD")) {
                        e->reg->reset("HARD");
                    }
                    break;

                case domain_event_e::RETENTION_RESTORE:
                    if (e->is_retained && e->has_saved_mirror) {
                        e->reg->predict(e->saved_mirror);
                        e->corrupt_uninit = false;
                    }
                    break;

                case domain_event_e::RETENTION_HAZARD:
                    e->has_saved_mirror = false;
                    e->corrupt_uninit   = true;
                    break;
                }
            }
        });
    }
};

inline void notify_uvm_domain_por(const std::string& domain_name) {
    sclp_uvm_ral_manager::instance().clear_corrupt_on_reset(domain_name);
}

namespace detail {
inline const sclp_uvm_ral_manager& g_sclp_uvm_auto_reg = sclp_uvm_ral_manager::instance();
} // namespace detail

} // namespace bridge
} // namespace sc_lp

#endif // UVM_INCLUDED && !SCLP_DISABLE && !SCLP_BRIDGE_UVM_ACTIVATED_
