/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

  sclp_cpf_parser.h -- Si2 Common Power Format (CPF 2.0) Tcl loader and
                       semantic lowering pass into `sc_lp::upf_design_intent`.

 *****************************************************************************/

#ifndef SCLP_UPF_CPF_PARSER_H_INCLUDED_
#define SCLP_UPF_CPF_PARSER_H_INCLUDED_

#include "sysc_lp/kernel/sclp_cmnhdr.h"
#include "sysc_lp/upf/sclp_upf_ir.h"

#include <string>
#include <string_view>

namespace sc_lp {

class SCLP_API sclp_cpf_parser {
public:
    static bool load_file(const std::string& filepath, upf_design_intent& out_ir, std::string* err_out = nullptr);
    static bool parse_string(std::string_view cpf_script, upf_design_intent& out_ir, std::string* err_out = nullptr);
    static bool load_string(std::string_view cpf_script, upf_design_intent& out_ir, std::string* err_out = nullptr) {
        return parse_string(cpf_script, out_ir, err_out);
    }
};

} // namespace sc_lp

#endif /* SCLP_UPF_CPF_PARSER_H_INCLUDED_ */
