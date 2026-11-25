/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

 *****************************************************************************/

#include "sysc_lp/upf/sclp_upf_ir.h"

#include <algorithm>

namespace sc_lp {

void upf_design_intent::clear() {
    design_top.clear();
    domains.clear();
    supply_ports.clear();
    supply_nets.clear();
    connections.clear();
    supply_sets.clear();
    power_switches.clear();
    psts.clear();
    isolations.clear();
    retentions.clear();
    level_shifters.clear();
}

std::string upf_design_intent::normalize_path(std::string_view raw, std::string_view scope) {
    while (!raw.empty() && (raw.front() == ' ' || raw.front() == '\t' || raw.front() == '/')) {
        raw.remove_prefix(1);
    }
    while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t' || raw.back() == '/')) {
        raw.remove_suffix(1);
    }
    if (raw.empty() || raw == ".") {
        std::string s(scope);
        std::replace(s.begin(), s.end(), '/', '.');
        return s;
    }

    std::string item(raw);
    std::replace(item.begin(), item.end(), '/', '.');

    if (scope.empty() || scope == ".") {
        return item;
    }

    std::string norm_scope(scope);
    std::replace(norm_scope.begin(), norm_scope.end(), '/', '.');
    while (!norm_scope.empty() && norm_scope.front() == '.') {
        norm_scope.erase(norm_scope.begin());
    }
    while (!norm_scope.empty() && norm_scope.back() == '.') {
        norm_scope.pop_back();
    }

    if (norm_scope.empty()) {
        return item;
    }
    if (item == norm_scope ||
        (item.size() > norm_scope.size() &&
         item.compare(0, norm_scope.size(), norm_scope) == 0 &&
         item[norm_scope.size()] == '.')) {
        return item;
    }
    return norm_scope + "." + item;
}

} // namespace sc_lp
