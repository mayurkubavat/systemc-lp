/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

 *****************************************************************************/

#include "sysc_lp/upf/sclp_upf_ir.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace sc_lp {

namespace {

std::string canonicalize_hdl_tokens(std::string_view in) {
    std::string tmp;
    tmp.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '\\') {
            // Verilog escaped identifier: copy until whitespace without the leading '\'
            ++i;
            while (i < in.size() && in[i] != ' ' && in[i] != '\t') {
                tmp.push_back(in[i]);
                ++i;
            }
            if (i + 1 < in.size() && in[i + 1] == '/') {
                // Swallow trailing space before hierarchy separator
            }
            continue;
        }
        if (in[i] == '/') {
            tmp.push_back('.');
        } else {
            tmp.push_back(in[i]);
        }
    }

    // Replace Verilator flattened tokens (__DOT__, __BRA__, __KET__)
    auto replace_all = [](std::string& s, std::string_view from, std::string_view to) {
        size_t pos = 0;
        while ((pos = s.find(from, pos)) != std::string::npos) {
            s.replace(pos, from.size(), to);
            pos += to.size();
        }
    };
    replace_all(tmp, "__DOT__", ".");
    replace_all(tmp, "__BRA__", "[");
    replace_all(tmp, "__KET__", "]");

    while (!tmp.empty() && (tmp.front() == '.' || tmp.front() == ' ' || tmp.front() == '\t')) {
        tmp.erase(tmp.begin());
    }
    while (!tmp.empty() && (tmp.back() == '.' || tmp.back() == ' ' || tmp.back() == '\t')) {
        tmp.pop_back();
    }
    return tmp;
}

} // namespace

void upf_design_intent::clear() {
    design_top.clear();
    domains.clear();
    supply_ports.clear();
    supply_nets.clear();
    connections.clear();
    supply_sets.clear();
    power_state_groups.clear();
    power_switches.clear();
    psts.clear();
    isolations.clear();
    retentions.clear();
    retention_element_lists.clear();
    level_shifters.clear();
    port_attributes.clear();
    simstate_behaviors.clear();
    corruption_controls.clear();
    inrush_limits.clear();
}

void upf_design_intent::expand_retention_strategy(
    const upf_retention_def&  rdef,
    std::vector<std::string>& elements_out,
    std::vector<std::string>& exclude_out) const
{
    elements_out.clear();
    exclude_out = rdef.exclude_elements;

    for (const auto& el : rdef.elements) {
        auto it = retention_element_lists.find(el);
        if (it == retention_element_lists.end()) {
            const size_t dot = el.rfind('.');
            if (dot != std::string::npos) {
                const std::string prefix = el.substr(0, dot);
                const std::string leaf   = el.substr(dot + 1);
                if (prefix == design_top || domains.count(rdef.domain) > 0) {
                    it = retention_element_lists.find(leaf);
                }
            }
        }
        if (it != retention_element_lists.end()) {
            elements_out.insert(elements_out.end(), it->second.elements.begin(), it->second.elements.end());
            exclude_out.insert(exclude_out.end(), it->second.exclude_elements.begin(), it->second.exclude_elements.end());
        } else {
            elements_out.push_back(el);
        }
    }
}

std::string upf_design_intent::normalize_path(std::string_view raw, std::string_view scope) {
    while (!raw.empty() && (raw.front() == ' ' || raw.front() == '\t')) {
        raw.remove_prefix(1);
    }
    const bool is_root_abs = (!raw.empty() && raw.front() == '/');
    while (!raw.empty() && (raw.front() == ' ' || raw.front() == '\t' || raw.front() == '/')) {
        raw.remove_prefix(1);
    }
    while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t' || raw.back() == '/')) {
        raw.remove_suffix(1);
    }
    const std::string norm_scope = is_root_abs
        ? std::string{}
        : canonicalize_hdl_tokens(scope == "." ? std::string_view{} : scope);
    if (raw.empty() || raw == ".") {
        return norm_scope;
    }

    const std::string item = canonicalize_hdl_tokens(raw);
    if (norm_scope.empty() || item.empty()) {
        return item;
    }
    if (item == norm_scope ||
        (item.size() > norm_scope.size() &&
         item.compare(0, norm_scope.size(), norm_scope) == 0 &&
         (item[norm_scope.size()] == '.' || item[norm_scope.size()] == '['))) {
        return item;
    }
    return norm_scope + "." + item;
}

bool upf_design_intent::glob_match(std::string_view pat, std::string_view txt) noexcept {
    size_t p = 0;
    size_t t = 0;
    size_t star_p = std::string_view::npos;
    size_t star_t = 0;

    while (t < txt.size()) {
        if (p < pat.size() && (pat[p] == '?' || pat[p] == txt[t])) {
            ++p;
            ++t;
        } else if (p < pat.size() && pat[p] == '*') {
            star_p = p++;
            star_t = t;
        } else if (star_p != std::string_view::npos) {
            p = star_p + 1;
            t = ++star_t;
        } else {
            return false;
        }
    }
    while (p < pat.size() && pat[p] == '*') {
        ++p;
    }
    return p == pat.size();
}

std::string upf_design_intent::strip_bit_slice(std::string_view path, int* msb_out, int* lsb_out) {
    if (msb_out) *msb_out = -1;
    if (lsb_out) *lsb_out = -1;
    if (path.empty() || path.back() != ']') {
        return std::string(path);
    }
    const size_t open = path.rfind('[');
    if (open == std::string_view::npos || open == 0) {
        return std::string(path);
    }
    // Distinguish genblk[0].sig (already excluded since ']' is at back) vs array element vs bit-slice [msb:lsb]
    const std::string_view inside = path.substr(open + 1, path.size() - open - 2);
    const size_t colon = inside.find(':');
    if (colon != std::string_view::npos) {
        std::string msb_s(inside.substr(0, colon));
        std::string lsb_s(inside.substr(colon + 1));
        if (msb_out) *msb_out = std::atoi(msb_s.c_str());
        if (lsb_out) *lsb_out = std::atoi(lsb_s.c_str());
        return std::string(path.substr(0, open));
    }
    return std::string(path);
}

} // namespace sc_lp
