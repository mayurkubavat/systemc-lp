#include <sclp>
#include <cassert>
#include <cstring>
#include <iostream>

SC_MODULE(simple_dut) {
    sc_core::sc_in<bool>                     clk{"clk"};
    sc_core::sc_signal<sc_dt::sc_uint<32>>   state_reg{"state_reg"};

    SC_CTOR(simple_dut) {
        SC_METHOD(step);
        sensitive << clk.pos();
        dont_initialize();
    }

    void step() {
        state_reg.write(0xA5A50000u + 1u);
    }
};

int sc_main(int argc, char* argv[]) {
    bool expect_lp = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--expect-lp") == 0 && i + 1 < argc) {
            expect_lp = (std::strcmp(argv[++i], "1") == 0);
        }
    }

    sc_core::sc_clock clk("clk", 10, sc_core::SC_NS);
    simple_dut dut("dut");
    dut.clk(clk);

    sc_core::sc_start(15, sc_core::SC_NS);
    assert(sc_lp::upf::is_enabled() == expect_lp);
    assert(dut.state_reg.read() == 0xA5A50001u);

    // Call supply_off in ALL 4 builds (CLI-Off, CLI-On, Link-Stub, Compile-Disable)!
    sc_lp::upf::supply_off("VDD_MAIN");
    sc_core::sc_start(10, sc_core::SC_NS);

    if (expect_lp) {
        assert(dut.state_reg.read() == (~0xA5A50001u));
    } else {
        assert(dut.state_reg.read() == 0xA5A50001u);
    }

    std::cout << "test_swap_modes (expect_lp=" << expect_lp << "): PASS" << std::endl;
    return 0;
}
