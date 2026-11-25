// Pure SystemVerilog multi-domain RTL + IEEE 1801 UPF DPI-C stimulus helper (Strict Flow A)
// Zero custom power macros or supply pins on synthesizable RTL modules!

module sv_pmu (
    input  logic       clk,
    input  logic       rst_n,
    input  logic [4:0] cmd,
    input  logic       cmd_valid,
    input  logic       pwr_ack_in,
    output logic       pwr_en_o,
    output logic       iso_en_o,
    output logic       ret_save_o,
    output logic       ret_restore_o,
    output logic       core_por_n_o
);
    logic pwr_en_q      = 1'b1;
    logic iso_en_q      = 1'b0;
    logic ret_save_q    = 1'b0;
    logic ret_restore_q = 1'b0;
    logic core_por_n_q  = 1'b1;

    always_ff @(posedge clk or negedge rst_n) begin
        if (!rst_n) begin
            pwr_en_q      <= 1'b1;
            iso_en_q      <= 1'b0;
            ret_save_q    <= 1'b0;
            ret_restore_q <= 1'b0;
            core_por_n_q  <= 1'b1;
        end else begin
            ret_save_q    <= 1'b0;
            ret_restore_q <= 1'b0;
            if (cmd_valid) begin
                pwr_en_q      <= cmd[0];
                iso_en_q      <= cmd[1];
                ret_save_q    <= cmd[2];
                ret_restore_q <= cmd[3];
                core_por_n_q  <= cmd[4];
            end
        end
    end

    assign pwr_en_o      = pwr_en_q;
    assign iso_en_o      = iso_en_q;
    assign ret_save_o    = ret_save_q;
    assign ret_restore_o = ret_restore_q;
    assign core_por_n_o  = core_por_n_q;
endmodule

module sv_worker_core (
    input  logic        clk,
    input  logic        por_n,
    input  logic        cfg_we,
    input  logic        sram_we,
    input  logic [3:0]  sram_addr,
    input  logic [15:0] wdata,
    output logic [15:0] core_dout,
    output logic        core_valid
);
    logic [15:0] cfg_alpha_q;
    logic [15:0] cfg_beta_q;
    logic [15:0] acc_q;
    logic        valid_q;
    logic [31:0] sram_mem [0:15];

    always_ff @(posedge clk) begin
        if (!por_n) begin
            acc_q   <= 16'h0000;
            valid_q <= 1'b0;
        end else begin
            if (cfg_we) begin
                cfg_alpha_q <= wdata;
                cfg_beta_q  <= wdata ^ 16'h00FF;
            end
            if (sram_we) begin
                sram_mem[sram_addr] <= {16'hA500, wdata};
            end
            acc_q   <= acc_q + 16'd1;
            valid_q <= 1'b1;
        end
    end

    assign core_dout  = cfg_alpha_q + acc_q + sram_mem[sram_addr][15:0];
    assign core_valid = valid_q;
endmodule

module sv_subsys_dut (
    input  logic        clk,
    input  logic        rst_n,
    input  logic [4:0]  pmu_cmd,
    input  logic        pmu_cmd_valid,
    input  logic        sv_dpi_dvfs_low,
    input  logic        cfg_we,
    input  logic        sram_we,
    input  logic [3:0]  sram_addr,
    input  logic [15:0] wdata,
    output logic [15:0] core_dout,
    output logic        core_valid,
    output logic        pwr_ack_mon
);
    import UPF::*;

    logic pwr_en_w, iso_en_w, ret_save_w, ret_restore_w, core_por_n_w;
    logic pwr_ack_q;

    sv_pmu u_pmu (
        .clk          (clk),
        .rst_n        (rst_n),
        .cmd          (pmu_cmd),
        .cmd_valid    (pmu_cmd_valid),
        .pwr_ack_in   (pwr_ack_q),
        .pwr_en_o     (pwr_en_w),
        .iso_en_o     (iso_en_w),
        .ret_save_o   (ret_save_w),
        .ret_restore_o(ret_restore_w),
        .core_por_n_o (core_por_n_w)
    );

    sv_worker_core u_core (
        .clk       (clk),
        .por_n     (core_por_n_w),
        .cfg_we    (cfg_we & ~iso_en_w),
        .sram_we   (sram_we & ~iso_en_w),
        .sram_addr (sram_addr),
        .wdata     (wdata),
        .core_dout (core_dout),
        .core_valid(core_valid)
    );

    // Exercise IEEE 1801 `import UPF::*;` DPI calls directly from SystemVerilog!
    always_ff @(posedge clk) begin
        if (rst_n) begin
            if (sv_dpi_dvfs_low) begin
                void'(supply_on("VDD_AON", 0.75));
            end else begin
                void'(supply_on("VDD_AON", 0.90));
            end
        end
    end

    assign pwr_ack_mon = pwr_ack_q;
endmodule
