/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

  sclp_tlm_guard.h -- TLM-2.0 power-domain target socket guard with automatic
                      DMI pointer invalidation (`invalidate_direct_mem_ptr`)
                      on power collapse (`ENTER_CORRUPT`) and DMI request gating.

 *****************************************************************************/

#ifndef SCLP_COMMUNICATION_TLM_GUARD_H_INCLUDED_
#define SCLP_COMMUNICATION_TLM_GUARD_H_INCLUDED_

#include "sysc_lp/kernel/sclp_simcontext.h"
#include "sysc_lp/utils/sclp_report_ids.h"

#include <tlm>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace sc_lp {

class sclp_tlm_domain_guard {
public:
    using dmi_invalidator_fn = std::function<void(sc_dt::uint64, sc_dt::uint64)>;

    explicit sclp_tlm_domain_guard(std::string domain_name, bool report_error_on_off_access = false)
      : m_state(std::make_shared<guard_state>())
    {
        m_state->domain       = std::move(domain_name);
        m_state->report_error = report_error_on_off_access;
#ifndef SCLP_DISABLE
        std::weak_ptr<guard_state> wp = m_state;
        sclp_simcontext::instance().add_domain_observer(
            [wp](const sclp_runtime_domain& dom, domain_event_e ev) {
                if (ev != domain_event_e::ENTER_CORRUPT) return;
                auto sp = wp.lock();
                if (!sp || dom.name != sp->domain) return;
                sp->invalidate_all();
            });
#endif
    }

    const std::string& domain_name() const noexcept { return m_state->domain; }

    void bind_bw_dmi(
        tlm::tlm_bw_direct_mem_if& bw_if,
        sc_dt::uint64              start_addr = 0,
        sc_dt::uint64              end_addr   = ~sc_dt::uint64(0))
    {
        add_dmi_invalidator(
            [&bw_if](sc_dt::uint64 s, sc_dt::uint64 e) {
                bw_if.invalidate_direct_mem_ptr(s, e);
            },
            start_addr,
            end_addr);
    }

    template <typename TargetSocket>
    void bind_target_socket(
        TargetSocket& sock,
        sc_dt::uint64 start_addr = 0,
        sc_dt::uint64 end_addr   = ~sc_dt::uint64(0))
    {
        add_dmi_invalidator(
            [&sock](sc_dt::uint64 s, sc_dt::uint64 e) {
                sock->invalidate_direct_mem_ptr(s, e);
            },
            start_addr,
            end_addr);
    }

    void add_dmi_invalidator(
        dmi_invalidator_fn fn,
        sc_dt::uint64      start_addr = 0,
        sc_dt::uint64      end_addr   = ~sc_dt::uint64(0))
    {
        if (!fn) return;
        m_state->invalidators.push_back(dmi_entry{std::move(fn), start_addr, end_addr});
    }

    void invalidate_dmi() const {
        m_state->invalidate_all();
    }

    uint64_t dmi_invalidation_count() const noexcept {
        return m_state->invalidation_count;
    }

    bool check_and_gate(tlm::tlm_generic_payload& trans) const {
#ifdef SCLP_DISABLE
        (void)trans;
        return true;
#else
        if (!sclp_simcontext::instance().is_enabled()) {
            return true;
        }
        if (sclp_simcontext::instance().get_domain_simstate(m_state->domain) != simstate_e::NORMAL) {
            trans.set_dmi_allowed(false);
            trans.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
            if (m_state->report_error) {
                std::string msg = "TLM transaction targeted powered-off domain '" + m_state->domain + "'";
                SC_REPORT_ERROR(SCLP_ID_ISO_VIOLATION_, msg.c_str());
            }
            return false;
        }
        return true;
#endif
    }

    bool gate_dmi(tlm::tlm_generic_payload& trans, tlm::tlm_dmi& dmi_data) const {
#ifdef SCLP_DISABLE
        (void)trans;
        (void)dmi_data;
        return true;
#else
        if (!sclp_simcontext::instance().is_enabled()) {
            return true;
        }
        if (sclp_simcontext::instance().get_domain_simstate(m_state->domain) != simstate_e::NORMAL) {
            trans.set_dmi_allowed(false);
            dmi_data.allow_none();
            dmi_data.set_start_address(0);
            dmi_data.set_end_address(0);
            if (m_state->report_error) {
                std::string msg = "TLM DMI request targeted powered-off domain '" + m_state->domain + "'";
                SC_REPORT_ERROR(SCLP_ID_ISO_VIOLATION_, msg.c_str());
            }
            return false;
        }
        return true;
#endif
    }

private:
    struct dmi_entry {
        dmi_invalidator_fn fn;
        sc_dt::uint64      start_addr = 0;
        sc_dt::uint64      end_addr   = ~sc_dt::uint64(0);
    };

    struct guard_state {
        std::string            domain;
        bool                   report_error       = false;
        uint64_t               invalidation_count = 0;
        std::vector<dmi_entry> invalidators;

        void invalidate_all() {
            ++invalidation_count;
            for (const auto& entry : invalidators) {
                if (entry.fn) entry.fn(entry.start_addr, entry.end_addr);
            }
        }
    };

    std::shared_ptr<guard_state> m_state;
};

} // namespace sc_lp

#endif /* SCLP_COMMUNICATION_TLM_GUARD_H_INCLUDED_ */
