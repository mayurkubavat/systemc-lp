/*****************************************************************************

  Licensed under the Apache License, Version 2.0 (the "License");

  systemc_lp_upf_pkg.sv -- IEEE Std 1801 SystemVerilog `package UPF;` DPI-C
                           bridge synchronized with sc_lp::upf::*.

 *****************************************************************************/

package UPF;

    typedef enum int {
        OFF          = 0,
        UNDETERMINED = 1,
        PARTIAL_ON   = 2,
        FULL_ON      = 3
    } state;

    typedef enum int {
        NORMAL                  = 0,
        CORRUPT                 = 1,
        CORRUPT_ON_ACTIVITY     = 2,
        CORRUPT_STATE_ON_CHANGE = 3
    } power_state_simstate;

    typedef struct packed {
        state      st;
        int signed voltage; // microvolts
    } supply_net_type;

    import "DPI-C" function bit  sclp_dpi_supply_on(input string pad_name, input real value);
    import "DPI-C" function bit  sclp_dpi_supply_off(input string pad_name);
    import "DPI-C" function bit  sclp_dpi_supply_partial_on(input string pad_name, input real value);
    import "DPI-C" function int  sclp_dpi_get_supply_state(input string pad_name);
    import "DPI-C" function real sclp_dpi_get_supply_voltage(input string pad_name);
    import "DPI-C" function int  sclp_dpi_get_domain_simstate(input string domain_name);

    function automatic bit supply_on(input string pad_name, input real value = 1.0);
        return sclp_dpi_supply_on(pad_name, value);
    endfunction

    function automatic bit supply_off(input string pad_name);
        return sclp_dpi_supply_off(pad_name);
    endfunction

    function automatic bit supply_partial_on(input string pad_name, input real value = 0.5);
        return sclp_dpi_supply_partial_on(pad_name, value);
    endfunction

    function automatic real get_supply_voltage(input supply_net_type s);
        return real'(s.voltage) * 1.0e-6;
    endfunction

    function automatic bit get_supply_on_state(input supply_net_type s);
        return (s.st == FULL_ON);
    endfunction

    function automatic supply_net_type query_supply(input string pad_name);
        supply_net_type res;
        res.st      = state'(sclp_dpi_get_supply_state(pad_name));
        res.voltage = int'(sclp_dpi_get_supply_voltage(pad_name) * 1.0e6);
        return res;
    endfunction

    function automatic power_state_simstate get_domain_simstate(input string domain_name);
        return power_state_simstate'(sclp_dpi_get_domain_simstate(domain_name));
    endfunction

endpackage : UPF
