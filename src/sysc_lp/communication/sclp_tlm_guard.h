/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

 *****************************************************************************/

#ifndef SCLP_COMMUNICATION_TLM_GUARD_H_INCLUDED_
#define SCLP_COMMUNICATION_TLM_GUARD_H_INCLUDED_

#include "sysc_lp/kernel/sclp_simcontext.h"
#include "sysc_lp/utils/sclp_report_ids.h"

#include <tlm>
#include <string>

namespace sc_lp {

class sclp_tlm_domain_guard {
public:
    explicit sclp_tlm_domain_guard(std::string domain_name, bool report_error_on_off_access = false)
      : m_domain(std::move(domain_name))
      , m_report_error(report_error_on_off_access)
    {}

    bool check_and_gate(tlm::tlm_generic_payload& trans) const {
        if (!sclp_simcontext::instance().is_enabled()) {
            return true;
        }
        if (sclp_simcontext::instance().get_domain_simstate(m_domain) != simstate_e::NORMAL) {
            trans.set_response_status(tlm::TLM_ADDRESS_ERROR_RESPONSE);
            if (m_report_error) {
                std::string msg = "TLM transaction targeted powered-off domain '" + m_domain + "'";
                SC_REPORT_ERROR(SCLP_ID_ISO_VIOLATION_, msg.c_str());
            }
            return false;
        }
        return true;
    }

private:
    std::string m_domain;
    bool        m_report_error;
};

} // namespace sc_lp

#endif /* SCLP_COMMUNICATION_TLM_GUARD_H_INCLUDED_ */
