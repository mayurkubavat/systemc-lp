#include <systemc-lp>
#include <cstring>
#include <iostream>

#define SCLP_CHECK(cond) \
    do { \
        if (!(cond)) { \
            std::cerr << "CHECK FAILED at " << __FILE__ << ":" << __LINE__ << ": " #cond << std::endl; \
            return 1; \
        } \
    } while (false)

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
    SCLP_CHECK(sc_lp::upf::is_enabled() == expect_lp);
    SCLP_CHECK(dut.state_reg.read() == 0xA5A50001u);

    sc_lp::upf::supply_off("VDD_MAIN");
    sc_core::sc_start(10, sc_core::SC_NS);

    if (expect_lp) {
        SCLP_CHECK(dut.state_reg.read() == (~0xA5A50001u));
    } else {
        SCLP_CHECK(dut.state_reg.read() == 0xA5A50001u);
    }

    std::cout << "test_swap_modes (expect_lp=" << expect_lp << "): PASS" << std::endl;
    return 0;
}
