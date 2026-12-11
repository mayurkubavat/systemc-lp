// Pure SystemVerilog multi-instance tile + IEEE 1801 `import UPF::*;` DPI-C
// supply controller for Wave 2b SV<->SC level-shifter & inrush co-simulation.
// Strict Flow A: zero low-power macros or supply pins on synthesizable RTL.

module sv_ls_tile (
    input  logic        clk,
    input  logic        rst_n,
    input  logic [15:0] aon_din,
    input  logic [15:0] peer_din,
    input  logic [1:0]  dpi_volt_cmd,
    output logic [15:0] to_aon_dout,
    output logic [15:0] to_peer_dout
);
    import UPF::*;

    logic [15:0] state_q;
    logic [15:0] peer_obs_q;
    logic [15:0] internal_cross_q;

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            state_q          <= 16'h0000;
            peer_obs_q       <= 16'h0000;
            internal_cross_q <= 16'h0000;
        end else begin
            state_q          <= aon_din + 16'h0001;
            peer_obs_q       <= peer_din ^ 16'h00AA;
            internal_cross_q <= aon_din ^ 16'h55AA;

            // Exercise IEEE 1801 UPF DPI-C voltage control directly from SV
            if (dpi_volt_cmd == 2'd1) begin
                void'(supply_on("VDD_LV", 0.75));
            end else if (dpi_volt_cmd == 2'd2) begin
                void'(supply_on("VDD_LV", 1.15));
            end else if (dpi_volt_cmd == 2'd3) begin
                void'(supply_on("VDD_HV", 1.05));
            end
        end
    end

    assign to_aon_dout  = state_q;
    assign to_peer_dout = state_q ^ 16'h00F0;
endmodule
