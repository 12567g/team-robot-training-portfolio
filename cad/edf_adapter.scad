// =====================================================================
//  76.8 mm 涵道口 → 50 mm EDF 转接环（赛道A 第2组 · W2 CAD 交付物）
//  ---------------------------------------------------------------------
//  背景：原版底盘 Bottom.stl 的涵道内孔实测 ⌀76.8 mm（对应 3 英寸桨）。
//       我们要装的是 50 mm EDF，筒体外径通常 55–60 mm，直接放进去会漏气。
//        这个环把 76.8 的孔收口到 EDF 筒体外径，保证气流只从 EDF 走。
//
//  用法：
//    1) 用卡尺量你的 EDF 筒体外径，填到 edf_od；
//    2) OpenSCAD 里 F5 预览、F6 渲染、导出 STL；
//    3) 切片：层高 0.2、4 道墙、20% 填充；不需要支撑（平放）。
//
//  注意：这是 W3 的装配件，**不通电、不装桨**，只做配合验证。
// =====================================================================

/* [尺寸] */
bore_d      = 76.8;   // 底盘涵道内孔（STL 实测，别改）
fit_clear   = 0.25;   // 单边配合间隙：紧了调小，松了调大
edf_od      = 56.0;   // ★ 你的 50 mm EDF 筒体外径（必须实测）
edf_clear   = 0.30;   // EDF 与环内壁的单边间隙
ring_h      = 14.0;   // 环高（伸进涵道的长度）
lip_w       = 2.4;    // 法兰宽度（搭在底盘面上，防止掉进去）
lip_t       = 1.6;    // 法兰厚度

/* [安装耳] */
tabs        = true;   // 是否打印 3 个安装耳
tab_len     = 10.0;
tab_w       = 7.0;
tab_t       = 2.4;
tab_hole_d  = 2.4;    // M2.5 通孔

/* [质量] */
$fn         = 96;

// ---------------------------------------------------------------------
module ring() {
    difference() {
        union() {
            // 插入涵道的筒
            cylinder(d = bore_d - 2 * fit_clear, h = ring_h);
            // 顶部法兰，防止整个环掉进涵道
            translate([0, 0, ring_h])
                cylinder(d = bore_d - 2 * fit_clear + 2 * lip_w, h = lip_t);
        }
        // 内孔（EDF 穿过去的位置）
        translate([0, 0, -0.5])
            cylinder(d = edf_od + 2 * edf_clear, h = ring_h + lip_t + 1);
    }
}

module tabs3() {
    if (tabs) {
        for (i = [0 : 120 : 359]) {
            rotate([0, 0, i])
                translate([(edf_od + 2 * edf_clear) / 2 - 1, -tab_w / 2, ring_h + lip_t - tab_t])
                    difference() {
                        cube([tab_len, tab_w, tab_t]);
                        translate([tab_len - 3.2, tab_w / 2, -0.1])
                            cylinder(d = tab_hole_d, h = tab_t + 0.2);
                    }
        }
    }
}

module adapter() {
    union() {
        ring();
        tabs3();
    }
}

adapter();

// 打印前自检（OpenSCAD 控制台会打印这些值）
echo(str("底盘孔 ⌀", bore_d, " → 环外径 ⌀", bore_d - 2 * fit_clear));
echo(str("EDF 筒体 ⌀", edf_od, " → 环内径 ⌀", edf_od + 2 * edf_clear));
echo(str("过流面积比 = ", pow((edf_od) / bore_d, 2)));
echo("若 edf_od 还是默认 56.0，说明你还没量 —— 先量再打印");
