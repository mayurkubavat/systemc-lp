/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

 *****************************************************************************/

#ifndef SCLP_UTILS_REPORT_IDS_H_INCLUDED_
#define SCLP_UTILS_REPORT_IDS_H_INCLUDED_

namespace sc_lp {

inline constexpr const char* SCLP_ID_INFO_          = "/Accellera/SystemC-LP/INFO";
inline constexpr const char* SCLP_ID_UPF_PARSE_     = "/Accellera/SystemC-LP/UPF_PARSE";
inline constexpr const char* SCLP_ID_ELABORATION_   = "/Accellera/SystemC-LP/ELABORATION";
inline constexpr const char* SCLP_ID_SUPPLY_        = "/Accellera/SystemC-LP/SUPPLY";
inline constexpr const char* SCLP_ID_PST_ILLEGAL_   = "/Accellera/SystemC-LP/PST_ILLEGAL";
inline constexpr const char* SCLP_ID_ISO_VIOLATION_ = "/Accellera/SystemC-LP/ISO_VIOLATION";
inline constexpr const char* SCLP_ID_RET_HAZARD_    = "/Accellera/SystemC-LP/RET_HAZARD";
inline constexpr const char* SCLP_ID_LS_VIOLATION_           = "/Accellera/SystemC-LP/LS_VIOLATION";
inline constexpr const char* SCLP_ID_RAL_CORRUPT_            = "/Accellera/SystemC-LP/RAL_CORRUPT";
inline constexpr const char* SCLP_ID_RET_CLOBBERED_BY_RESET_ = "/Accellera/SystemC-LP/RET_CLOBBERED_BY_RESET";
inline constexpr const char* SCLP_ID_LINT_                   = "/Accellera/SystemC-LP/LINT";

} // namespace sc_lp

#endif /* SCLP_UTILS_REPORT_IDS_H_INCLUDED_ */
