* Differential write with an isolated NMOS read stack. Q=1 discharges RBL.
.subckt vrf8t q qb wbl wblb rbl wwl rwl vdd vss
Npu0 q qb vdd vdd pmos_sram l=21n nfin=1
Npd0 q qb vss vss nmos_sram l=21n nfin=2
Npu1 qb q vdd vdd pmos_sram l=21n nfin=1
Npd1 qb q vss vss nmos_sram l=21n nfin=2
Nwr0 q wwl wbl vss nmos_sram l=21n nfin=2
Nwr1 qb wwl wblb vss nmos_sram l=21n nfin=2
Nrd0 rbl rwl mid vss nmos_sram l=21n nfin=3
Nrd1 mid q vss vss nmos_sram l=21n nfin=3
.ends vrf8t

* The loaded clock delay line and the final write pulse inverters use LVT.
* Supplies are explicit for separate rail measurements.
.subckt inv i o vp vn params: f=2
Np o i vp vp pmos_rvt l=21n nfin={f}
Nn o i vn vn nmos_rvt l=21n nfin={f}
.ends inv

* Preserve the ten-fin budget while speeding up discharge of the write bus.
.subckt dinb_inv i o vp vn
Np o i vp vp pmos_rvt l=21n nfin=4
Nn o i vn vn nmos_rvt l=21n nfin=6
.ends dinb_inv

.subckt delay_inv i o vp vn params: f=3
Np o i vp vp pmos_lvt l=21n nfin={f}
Nn o i vn vn nmos_lvt l=21n nfin={f}
.ends delay_inv

.subckt nand2 a b y vp vn params: f=2
Npa y a vp vp pmos_rvt l=21n nfin={f}
Npb y b vp vp pmos_rvt l=21n nfin={f}
Nna y a mid vn nmos_rvt l=21n nfin={2*f}
Nnb mid b vn vn nmos_rvt l=21n nfin={2*f}
.ends nand2

.subckt and2 a b y vp vn params: f=4 front=2
Xand a b yb vp vn nand2 f={front}
Xbuf yb y vp vn inv f={f}
.ends and2

* Five parallel fingers with a five-fin PMOS and a four-fin NMOS.
.subckt read_pulse a b y vp vn
Xand a b yb vp vn nand2 f=10
Np y yb vp vp pmos_rvt l=21n nfin=25
Nn y yb vn vn nmos_rvt l=21n nfin=20
.ends read_pulse

* Eight three-fin fingers per device limit write release delay at SS.
.subckt write_pulse a b y vp vn
Xand a b yb vp vn nand2 f=10
Np y yb vp vp pmos_lvt l=21n nfin=24
Nn y yb vn vn nmos_lvt l=21n nfin=24
.ends write_pulse

* Three predecoded pairs and a bank-qualified wordline pulse.
.subckt word a b c en wl vp vn params: drive=12
Npa y a vp vp pmos_rvt l=21n nfin=3
Npb y b vp vp pmos_rvt l=21n nfin=3
Npc y c vp vp pmos_rvt l=21n nfin=3
Npe y en vp vp pmos_rvt l=21n nfin=3
Nne y en s0 vn nmos_rvt l=21n nfin=8
Nna s0 a s1 vn nmos_rvt l=21n nfin=8
Nnb s1 b s2 vn nmos_rvt l=21n nfin=8
Nnc s2 c vn vn nmos_rvt l=21n nfin=8
Xout y wl vp vn inv f={drive}
.ends word

* Static transmission-gate latch, transparent when en is high.
.subckt latch d en enb q vp vn params: f=3
Nin gated en d vn nmos_rvt l=21n nfin=2
Nip gated enb d vp pmos_rvt l=21n nfin=2
Xn gated qb vp vn inv
Xq qb q vp vn inv f={f}
Nfn gated enb q vn nmos_rvt l=21n nfin=1
Nfp gated en q vp pmos_rvt l=21n nfin=1
.ends latch

* Qualify the phase generator with a low-transparent latch. Keep input
* flops clocked so an idle cycle can retire the previous enables.
.subckt phase_start re we clk clkb t1 vp vn
Npa idle re mid vp pmos_rvt l=21n nfin=4
Npb mid we vp vp pmos_rvt l=21n nfin=4
Nna idle re vn vn nmos_rvt l=21n nfin=2
Nnb idle we vn vn nmos_rvt l=21n nfin=2
Xany idle request vp vn inv
Xarm request clkb clk active vp vn latch
Xstart clk active t1 vp vn nand2 f=4
.ends phase_start

.subckt posedge d clk clkb q vp vn params: f=3
Xm d clkb clk m vp vn latch
Xs m clk clkb q vp vn latch f={f}
.ends posedge

* Unselected bitlines remain high. The sense output is active high.
.subckt column din dinb we evaluate wbl wblb rbl sense vp vn
Xw dinb we wbl vp vn nand2 f=6
Xwb din we wblb vp vn nand2 f=6
Npre rbl evaluate vp vp pmos_rvt l=21n nfin=8
Nsp sense rbl vp vp pmos_rvt l=21n nfin=12
Nsn sense rbl vn vn nmos_rvt l=21n nfin=2
.ends column

* Unselected banks have sense=0. Capture only after the selected bank settles.
.subckt collect a b c d cap capb q vp vn
Npa s0 a vp vp pmos_rvt l=21n nfin=8
Npb s1 b s0 vp pmos_rvt l=21n nfin=8
Npc s2 c s1 vp pmos_rvt l=21n nfin=8
Npd yb d s2 vp pmos_rvt l=21n nfin=8
Nna yb a vn vn nmos_rvt l=21n nfin=2
Nnb yb b vn vn nmos_rvt l=21n nfin=2
Nnc yb c vn vn nmos_rvt l=21n nfin=2
Nnd yb d vn vn nmos_rvt l=21n nfin=2
Xpos yb y vp vn inv
Xhold y cap capb q vp vn latch
.ends collect
