; emulator-lift · Shape A / T1c —— 由 `emulator-lift-gen` 生成，⛔ 不手改、不 commit。
; 契约：%cpu = X86*（入口第一个参数）；%st = getelementptr i8, ptr %cpu, i64 0（= cpu.r[0] 的别名；r[0..7] + eflags@+32）；
;       %mem = guest EA 0 的宿主基址；%ea = resume EA；返回值 = 下一个 guest EA。
; 不 inline 的指令 = 生成期硬失败（发射器不再有单指令宿主原语）；
; 指令计数 = 块边界 / 宿主调用前的内联 load/add/store `%cpu.insns`（D2 / D2b：只记条数，不推进虚拟时间）。
; S7 结构翻译（D53）：ret 站点 宿主ret=4 回派发器=0；call 站点 宿主call=0 lift_dyn=0 shim派发=0 其余派发=0；跨函数 jmp 尾巴调用=0 lift_dyn=0 派发=0；跨函数 jcc 尾巴调用=0（D2：按**臂**计）；tail call 站点合计=0
; 静态调用闭包（D14；--no-close-calls 关）= off：soft-roots=0；丢弃 越界=0 解不出=0 重叠=0；shim 目标跳过=0
; 代码指针立即数（D15；--no-close-stores 关）= off：soft-roots=0；丢弃 越界=0 解不出=0 重叠=0；shim 目标跳过=0；写内存 mov 的 imm32 站点=0（imm 落在可执行节内=0）
; 静态代码指针（D17；--no-close-data 关）= off：soft-roots=0；丢弃 越界=0 解不出=0 重叠=0（其中收之前就挡下=0）；shim 目标跳过=0；非可执行节的 4 字节对齐 dword 站点=0（值落在可执行节内=0，不同候选=0，已在入口集/已判过=0）
; 入口集收敛护栏（G3）：没有块的入口 EA=0（⇒ 退出入口集、指向它的边发 ret i32）
; 跳表入口（D21）：added=0（只加 entries；⛔ 0 新块 / 0 新指令）；可执行节 4 字节对齐 dword 站点=128（值=已建块首=0，不同目标=0）；已在入口集=0；孤儿提升=0
; 可执行节跳表目标（D26；--no-close-jmptab 关）= off：soft-roots=0（新增 unit 根 = **会新增块**；最终仍在入口集=0）；丢弃 越界=0 解不出=0 重叠=0；shim 目标跳过=0；不动点轮数=0；候选面：站点=0（值在可执行节内=0，不同候选=0，已在入口集=0，已是块首=0，可解码=0，解不出=0，被重叠挡下=0，shim 桩=0）
; EFLAGS 表示（S3-a：六位 i1 槽 + base 字；唯一出口 materialize）：物化调用=4（真的发 IR=0）；deliver 按位 cf=0 pf=0 af=0 zf=0 sf=0 of=0；kill（死位）=0
; 条件融合（S3-b：只做 cmp/test）：融合读者=0（jcc=0 setcc=0 cmovcc=0）；回退：P/NP=0 多生产者=0 非cmp/test=0 跨块=0 无直读式=0
; EFLAGS 活性（S3-c：块图上按 need_in/need_out 物化；escape = ALL；原子闸是块中途停机）：块=2；零 flags 块（need_out=∅ 且无活写）=0；need_in=ALL 的块=2；need_out=ALL 的块=2；escape=ALL 的块=2（ret=2 间接jmp/call=0 无块/shim/合成/dropped=0）；静态边落空=0
;   块尾物化位数按位：cf=2 pf=2 af=2 zf=2 sf=2 of=2（合计=12）；单指令宿主原语站点（必须为 0）=0；C2 原子闸站点=0；融合漏判（应恒 0）=0

declare void @llvm.trap()

define i32 @lift_old_401000(ptr %cpu, ptr %mem, i32 %ea) {
entry:
  %st = getelementptr i8, ptr %cpu, i64 0
  %t0 = getelementptr i8, ptr %cpu, i64 1664
  switch i32 %ea, label %bad [
    i32 4198400, label %bb_401000
  ]

bad:
  call void @llvm.trap()
  unreachable

bb_401000:
  %t2 = getelementptr i8, ptr %cpu, i64 52
  %t1 = load i32, ptr %t2, align 4
  %t3 = zext i32 %t1 to i64
  %t4 = getelementptr i8, ptr %mem, i64 %t3
  %t5 = load i32, ptr %t4, align 1
  %t7 = getelementptr i8, ptr %cpu, i64 52
  %t6 = load i32, ptr %t7, align 4
  %t8 = zext i32 %t6 to i64
  %t9 = getelementptr i8, ptr %mem, i64 %t8
  store i32 287454020, ptr %t9, align 1
  %t10 = load i64, ptr %t0, align 8
  %t11 = add i64 %t10, 5
  store i64 %t11, ptr %t0, align 8
  %t12 = getelementptr i8, ptr %st, i64 0
  store i32 287454020, ptr %t12, align 4
  %t13 = getelementptr i8, ptr %st, i64 8
  store i32 %t5, ptr %t13, align 4
  %t14 = getelementptr i8, ptr %st, i64 16
  %t15 = load i32, ptr %t14, align 4
  %t16 = zext i32 %t15 to i64
  %t17 = getelementptr i8, ptr %mem, i64 %t16
  %t18 = load i32, ptr %t17, align 1
  %t19 = add i32 %t15, 4
  store i32 %t19, ptr %t14, align 4
  ret i32 %t18
}

%GuestRet = type { i32, i32 }
%LiftEntry = type { i32, ptr }
%g_401000_in = type { i32, i32, i32, i32, i32, i32, i32, i32, i32 }
%g_401000_out = type { i32, i32, i32, i32, i32, i32, i32, i32, i32, i32, i32 }
%g_401100_in = type { i32, i32, i32, i32, i32, i32, i32, i32, i32 }
%g_401100_out = type { i32, i32, i32, i32, i32, i32, i32, i32, i32, i32, i32 }
declare void @lift_tick_host(ptr, i32)
declare ptr @lift_proto_host(ptr)
declare void @lift_proto_d2d(ptr)
declare void @lift_proto_d2d_ok(ptr)
declare void @lift_proto_handoff(ptr, i32)
declare void @lift_proto_stop(ptr, i32, i32)
declare i32 @lift_proto_in_stub_page(ptr, i32)
declare i32 @lift_proto_shim_stub(ptr, ptr, i32)
declare i32 @lift_proto_step(ptr, ptr, i32, i32)
declare i1 @lift_proto_rep_bulk(ptr, i32, i32, i32)
declare void @lift_proto_fault_commit(ptr)
declare %GuestRet @lift_entry_miss(ptr, i32, i32)

define %LiftEntry @lookup_entry(i32 %ea) {
entry:
  switch i32 %ea, label %le_miss [
    i32 4198400, label %le_hit_401000
    i32 4198656, label %le_hit_401100
  ]
le_hit_401000:
  ret %LiftEntry { i32 0, ptr @g_401000 }
le_hit_401100:
  ret %LiftEntry { i32 0, ptr @g_401100 }
le_miss:
  ret %LiftEntry { i32 -1, ptr null }
}

define %GuestRet @lift_enter(ptr %host, ptr %mem, i32 %ret_ea, i32 %ea) {
entry:
  %t0 = call %LiftEntry @lookup_entry(i32 %ea)
  %t1 = extractvalue %LiftEntry %t0, 0
  %t2 = extractvalue %LiftEntry %t0, 1
  switch i32 %t1, label %en_miss [ i32 0, label %en_d i32 1, label %en_u ]
en_d:
  %t3 = call %GuestRet %t2(ptr %host, ptr %mem, i32 %ret_ea)
  ret %GuestRet %t3
en_u:
  %t4 = call %GuestRet @lift_entry_miss(ptr %host, i32 %ea, i32 1)
  ret %GuestRet %t4
en_miss:
  %t5 = call %GuestRet @lift_entry_miss(ptr %host, i32 %ea, i32 2)
  ret %GuestRet %t5
}

%GuestOut = type { i32, i32, i32, i32, i32, i32, i32, i32, i32, i32, i32, i64, <2 x i64> }
declare %GuestOut @lift_call_guest(ptr, ptr, ptr, i32, i32)
declare void @lift_proto_sync_not_dabi(ptr, i32)
declare void @lift_proto_sync_lost(ptr, i32, i32)
define %GuestOut @lift_call_guest_sync(ptr %host, ptr %mem, i32 %callee, i32 %ret_sentinel, i32 %argc, ptr %args) {
entry:
  %t6 = call %LiftEntry @lookup_entry(i32 %callee)
  %t7 = extractvalue %LiftEntry %t6, 0
  %t8 = icmp eq i32 %t7, 0
  br i1 %t8, label %cs_go, label %cs_bad
cs_bad:
  call void @lift_proto_sync_not_dabi(ptr %host, i32 %callee)
  %t9 = insertvalue %GuestOut zeroinitializer, i32 1, 0
  %t10 = insertvalue %GuestOut %t9, i32 %callee, 1
  %t11 = getelementptr i8, ptr %host, i64 0
  %t12 = load i32, ptr %t11, align 4
  %t13 = insertvalue %GuestOut %t10, i32 %t12, 2
  %t14 = getelementptr i8, ptr %host, i64 4
  %t15 = load i32, ptr %t14, align 4
  %t16 = insertvalue %GuestOut %t13, i32 %t15, 3
  %t17 = getelementptr i8, ptr %host, i64 8
  %t18 = load i32, ptr %t17, align 4
  %t19 = insertvalue %GuestOut %t16, i32 %t18, 4
  %t20 = getelementptr i8, ptr %host, i64 12
  %t21 = load i32, ptr %t20, align 4
  %t22 = insertvalue %GuestOut %t19, i32 %t21, 5
  %t23 = getelementptr i8, ptr %host, i64 16
  %t24 = load i32, ptr %t23, align 4
  %t25 = insertvalue %GuestOut %t22, i32 %t24, 6
  %t26 = getelementptr i8, ptr %host, i64 20
  %t27 = load i32, ptr %t26, align 4
  %t28 = insertvalue %GuestOut %t25, i32 %t27, 7
  %t29 = getelementptr i8, ptr %host, i64 24
  %t30 = load i32, ptr %t29, align 4
  %t31 = insertvalue %GuestOut %t28, i32 %t30, 8
  %t32 = getelementptr i8, ptr %host, i64 28
  %t33 = load i32, ptr %t32, align 4
  %t34 = insertvalue %GuestOut %t31, i32 %t33, 9
  %t35 = getelementptr i8, ptr %host, i64 32
  %t36 = load i32, ptr %t35, align 4
  %t37 = insertvalue %GuestOut %t34, i32 %t36, 10
  ret %GuestOut %t37
cs_go:
  %t38 = extractvalue %LiftEntry %t6, 1
  %t39 = getelementptr i8, ptr %host, i64 16
  %t40 = load i32, ptr %t39, align 4
  %t41 = add i32 %argc, 1
  %t42 = shl i32 %t41, 2
  %t43 = sub i32 %t40, %t42
  %t44 = zext i32 %t43 to i64
  %t45 = getelementptr i8, ptr %mem, i64 %t44
  store i32 %ret_sentinel, ptr %t45, align 4
  br label %cs_ah
cs_ah:
  %t46 = phi i32 [ 0, %cs_go ], [ %t47, %cs_ab ]
  %t48 = icmp uge i32 %t46, %argc
  br i1 %t48, label %cs_call, label %cs_ab
cs_ab:
  %t49 = getelementptr i32, ptr %args, i32 %t46
  %t50 = load i32, ptr %t49, align 4
  %t51 = zext i32 %t46 to i64
  %t52 = shl i64 %t51, 2
  %t53 = add i64 %t52, 4
  %t54 = add i64 %t44, %t53
  %t55 = getelementptr i8, ptr %mem, i64 %t54
  store i32 %t50, ptr %t55, align 4
  %t47 = add i32 %t46, 1
  br label %cs_ah
cs_call:
  store i32 %t43, ptr %t39, align 4
  %t56 = call %GuestRet %t38(ptr %host, ptr %mem, i32 %ret_sentinel)
  %t57 = extractvalue %GuestRet %t56, 0
  %t58 = extractvalue %GuestRet %t56, 1
  %t59 = icmp eq i32 %t57, 0
  br i1 %t59, label %cs_done, label %cs_chk_ho
cs_chk_ho:
  %t60 = icmp eq i32 %t57, 1073741824
  br i1 %t60, label %cs_ho, label %cs_esc
cs_ho:
  br label %cs_cont_hdr
cs_cont_hdr:
  %t61 = phi i32 [ %t58, %cs_ho ], [ %t66, %cs_cont_next ]
  %t62 = phi i32 [ 0, %cs_ho ], [ %t63, %cs_cont_next ]
  %t67 = icmp uge i32 %t62, 64
  br i1 %t67, label %cs_lost_budget, label %cs_cont_body
cs_cont_body:
  %t68 = icmp eq i32 %t61, 2147414032
  br i1 %t68, label %cs_seh_cur, label %cs_cont_body2
cs_cont_body2:
  %t69 = call i32 @lift_proto_in_stub_page(ptr %host, i32 %t61)
  %t70 = icmp ne i32 %t69, 0
  br i1 %t70, label %cs_cont_stub, label %cs_cont_step
cs_cont_stub:
  %t64 = call i32 @lift_proto_shim_stub(ptr %host, ptr %mem, i32 %t61)
  br label %cs_cont_chk
cs_cont_step:
  %t65 = call i32 @lift_proto_step(ptr %host, ptr %mem, i32 %t61, i32 1)
  br label %cs_cont_chk
cs_cont_chk:
  %t66 = phi i32 [ %t64, %cs_cont_stub ], [ %t65, %cs_cont_step ]
  %t71 = icmp eq i32 %t66, 2147414032
  br i1 %t71, label %cs_seh, label %cs_cont_neg
cs_cont_neg:
  %t72 = icmp slt i32 %t66, 0
  br i1 %t72, label %cs_cont_neg2, label %cs_cont_chk2
cs_cont_neg2:
  %t73 = icmp eq i32 %t66, -2
  br i1 %t73, label %cs_stop, label %cs_cont_neg3
cs_cont_neg3:
  %t74 = icmp eq i32 %t66, -3
  br i1 %t74, label %cs_lost_miss, label %cs_lost_other
cs_cont_chk2:
  %t75 = icmp eq i32 %t66, %ret_sentinel
  br i1 %t75, label %cs_done, label %cs_cont_next
cs_cont_next:
  %t63 = add i32 %t62, 1
  br label %cs_cont_hdr
cs_esc:
  %t76 = insertvalue %GuestOut zeroinitializer, i32 %t57, 0
  %t77 = insertvalue %GuestOut %t76, i32 %t58, 1
  %t78 = getelementptr i8, ptr %host, i64 0
  %t79 = load i32, ptr %t78, align 4
  %t80 = insertvalue %GuestOut %t77, i32 %t79, 2
  %t81 = getelementptr i8, ptr %host, i64 4
  %t82 = load i32, ptr %t81, align 4
  %t83 = insertvalue %GuestOut %t80, i32 %t82, 3
  %t84 = getelementptr i8, ptr %host, i64 8
  %t85 = load i32, ptr %t84, align 4
  %t86 = insertvalue %GuestOut %t83, i32 %t85, 4
  %t87 = getelementptr i8, ptr %host, i64 12
  %t88 = load i32, ptr %t87, align 4
  %t89 = insertvalue %GuestOut %t86, i32 %t88, 5
  %t90 = getelementptr i8, ptr %host, i64 16
  %t91 = load i32, ptr %t90, align 4
  %t92 = insertvalue %GuestOut %t89, i32 %t91, 6
  %t93 = getelementptr i8, ptr %host, i64 20
  %t94 = load i32, ptr %t93, align 4
  %t95 = insertvalue %GuestOut %t92, i32 %t94, 7
  %t96 = getelementptr i8, ptr %host, i64 24
  %t97 = load i32, ptr %t96, align 4
  %t98 = insertvalue %GuestOut %t95, i32 %t97, 8
  %t99 = getelementptr i8, ptr %host, i64 28
  %t100 = load i32, ptr %t99, align 4
  %t101 = insertvalue %GuestOut %t98, i32 %t100, 9
  %t102 = getelementptr i8, ptr %host, i64 32
  %t103 = load i32, ptr %t102, align 4
  %t104 = insertvalue %GuestOut %t101, i32 %t103, 10
  ret %GuestOut %t104
cs_seh:
  %t105 = insertvalue %GuestOut zeroinitializer, i32 3, 0
  %t106 = insertvalue %GuestOut %t105, i32 %t66, 1
  %t107 = getelementptr i8, ptr %host, i64 0
  %t108 = load i32, ptr %t107, align 4
  %t109 = insertvalue %GuestOut %t106, i32 %t108, 2
  %t110 = getelementptr i8, ptr %host, i64 4
  %t111 = load i32, ptr %t110, align 4
  %t112 = insertvalue %GuestOut %t109, i32 %t111, 3
  %t113 = getelementptr i8, ptr %host, i64 8
  %t114 = load i32, ptr %t113, align 4
  %t115 = insertvalue %GuestOut %t112, i32 %t114, 4
  %t116 = getelementptr i8, ptr %host, i64 12
  %t117 = load i32, ptr %t116, align 4
  %t118 = insertvalue %GuestOut %t115, i32 %t117, 5
  %t119 = getelementptr i8, ptr %host, i64 16
  %t120 = load i32, ptr %t119, align 4
  %t121 = insertvalue %GuestOut %t118, i32 %t120, 6
  %t122 = getelementptr i8, ptr %host, i64 20
  %t123 = load i32, ptr %t122, align 4
  %t124 = insertvalue %GuestOut %t121, i32 %t123, 7
  %t125 = getelementptr i8, ptr %host, i64 24
  %t126 = load i32, ptr %t125, align 4
  %t127 = insertvalue %GuestOut %t124, i32 %t126, 8
  %t128 = getelementptr i8, ptr %host, i64 28
  %t129 = load i32, ptr %t128, align 4
  %t130 = insertvalue %GuestOut %t127, i32 %t129, 9
  %t131 = getelementptr i8, ptr %host, i64 32
  %t132 = load i32, ptr %t131, align 4
  %t133 = insertvalue %GuestOut %t130, i32 %t132, 10
  ret %GuestOut %t133
cs_seh_cur:
  %t134 = insertvalue %GuestOut zeroinitializer, i32 3, 0
  %t135 = insertvalue %GuestOut %t134, i32 %t61, 1
  %t136 = getelementptr i8, ptr %host, i64 0
  %t137 = load i32, ptr %t136, align 4
  %t138 = insertvalue %GuestOut %t135, i32 %t137, 2
  %t139 = getelementptr i8, ptr %host, i64 4
  %t140 = load i32, ptr %t139, align 4
  %t141 = insertvalue %GuestOut %t138, i32 %t140, 3
  %t142 = getelementptr i8, ptr %host, i64 8
  %t143 = load i32, ptr %t142, align 4
  %t144 = insertvalue %GuestOut %t141, i32 %t143, 4
  %t145 = getelementptr i8, ptr %host, i64 12
  %t146 = load i32, ptr %t145, align 4
  %t147 = insertvalue %GuestOut %t144, i32 %t146, 5
  %t148 = getelementptr i8, ptr %host, i64 16
  %t149 = load i32, ptr %t148, align 4
  %t150 = insertvalue %GuestOut %t147, i32 %t149, 6
  %t151 = getelementptr i8, ptr %host, i64 20
  %t152 = load i32, ptr %t151, align 4
  %t153 = insertvalue %GuestOut %t150, i32 %t152, 7
  %t154 = getelementptr i8, ptr %host, i64 24
  %t155 = load i32, ptr %t154, align 4
  %t156 = insertvalue %GuestOut %t153, i32 %t155, 8
  %t157 = getelementptr i8, ptr %host, i64 28
  %t158 = load i32, ptr %t157, align 4
  %t159 = insertvalue %GuestOut %t156, i32 %t158, 9
  %t160 = getelementptr i8, ptr %host, i64 32
  %t161 = load i32, ptr %t160, align 4
  %t162 = insertvalue %GuestOut %t159, i32 %t161, 10
  ret %GuestOut %t162
cs_stop:
  %t163 = insertvalue %GuestOut zeroinitializer, i32 1, 0
  %t164 = insertvalue %GuestOut %t163, i32 0, 1
  %t165 = getelementptr i8, ptr %host, i64 0
  %t166 = load i32, ptr %t165, align 4
  %t167 = insertvalue %GuestOut %t164, i32 %t166, 2
  %t168 = getelementptr i8, ptr %host, i64 4
  %t169 = load i32, ptr %t168, align 4
  %t170 = insertvalue %GuestOut %t167, i32 %t169, 3
  %t171 = getelementptr i8, ptr %host, i64 8
  %t172 = load i32, ptr %t171, align 4
  %t173 = insertvalue %GuestOut %t170, i32 %t172, 4
  %t174 = getelementptr i8, ptr %host, i64 12
  %t175 = load i32, ptr %t174, align 4
  %t176 = insertvalue %GuestOut %t173, i32 %t175, 5
  %t177 = getelementptr i8, ptr %host, i64 16
  %t178 = load i32, ptr %t177, align 4
  %t179 = insertvalue %GuestOut %t176, i32 %t178, 6
  %t180 = getelementptr i8, ptr %host, i64 20
  %t181 = load i32, ptr %t180, align 4
  %t182 = insertvalue %GuestOut %t179, i32 %t181, 7
  %t183 = getelementptr i8, ptr %host, i64 24
  %t184 = load i32, ptr %t183, align 4
  %t185 = insertvalue %GuestOut %t182, i32 %t184, 8
  %t186 = getelementptr i8, ptr %host, i64 28
  %t187 = load i32, ptr %t186, align 4
  %t188 = insertvalue %GuestOut %t185, i32 %t187, 9
  %t189 = getelementptr i8, ptr %host, i64 32
  %t190 = load i32, ptr %t189, align 4
  %t191 = insertvalue %GuestOut %t188, i32 %t190, 10
  ret %GuestOut %t191
cs_lost_budget:
  call void @lift_proto_sync_lost(ptr %host, i32 %t61, i32 0)
  %t192 = insertvalue %GuestOut zeroinitializer, i32 1, 0
  %t193 = insertvalue %GuestOut %t192, i32 0, 1
  %t194 = getelementptr i8, ptr %host, i64 0
  %t195 = load i32, ptr %t194, align 4
  %t196 = insertvalue %GuestOut %t193, i32 %t195, 2
  %t197 = getelementptr i8, ptr %host, i64 4
  %t198 = load i32, ptr %t197, align 4
  %t199 = insertvalue %GuestOut %t196, i32 %t198, 3
  %t200 = getelementptr i8, ptr %host, i64 8
  %t201 = load i32, ptr %t200, align 4
  %t202 = insertvalue %GuestOut %t199, i32 %t201, 4
  %t203 = getelementptr i8, ptr %host, i64 12
  %t204 = load i32, ptr %t203, align 4
  %t205 = insertvalue %GuestOut %t202, i32 %t204, 5
  %t206 = getelementptr i8, ptr %host, i64 16
  %t207 = load i32, ptr %t206, align 4
  %t208 = insertvalue %GuestOut %t205, i32 %t207, 6
  %t209 = getelementptr i8, ptr %host, i64 20
  %t210 = load i32, ptr %t209, align 4
  %t211 = insertvalue %GuestOut %t208, i32 %t210, 7
  %t212 = getelementptr i8, ptr %host, i64 24
  %t213 = load i32, ptr %t212, align 4
  %t214 = insertvalue %GuestOut %t211, i32 %t213, 8
  %t215 = getelementptr i8, ptr %host, i64 28
  %t216 = load i32, ptr %t215, align 4
  %t217 = insertvalue %GuestOut %t214, i32 %t216, 9
  %t218 = getelementptr i8, ptr %host, i64 32
  %t219 = load i32, ptr %t218, align 4
  %t220 = insertvalue %GuestOut %t217, i32 %t219, 10
  ret %GuestOut %t220
cs_lost_miss:
  call void @lift_proto_sync_lost(ptr %host, i32 %t61, i32 1)
  %t221 = insertvalue %GuestOut zeroinitializer, i32 1, 0
  %t222 = insertvalue %GuestOut %t221, i32 0, 1
  %t223 = getelementptr i8, ptr %host, i64 0
  %t224 = load i32, ptr %t223, align 4
  %t225 = insertvalue %GuestOut %t222, i32 %t224, 2
  %t226 = getelementptr i8, ptr %host, i64 4
  %t227 = load i32, ptr %t226, align 4
  %t228 = insertvalue %GuestOut %t225, i32 %t227, 3
  %t229 = getelementptr i8, ptr %host, i64 8
  %t230 = load i32, ptr %t229, align 4
  %t231 = insertvalue %GuestOut %t228, i32 %t230, 4
  %t232 = getelementptr i8, ptr %host, i64 12
  %t233 = load i32, ptr %t232, align 4
  %t234 = insertvalue %GuestOut %t231, i32 %t233, 5
  %t235 = getelementptr i8, ptr %host, i64 16
  %t236 = load i32, ptr %t235, align 4
  %t237 = insertvalue %GuestOut %t234, i32 %t236, 6
  %t238 = getelementptr i8, ptr %host, i64 20
  %t239 = load i32, ptr %t238, align 4
  %t240 = insertvalue %GuestOut %t237, i32 %t239, 7
  %t241 = getelementptr i8, ptr %host, i64 24
  %t242 = load i32, ptr %t241, align 4
  %t243 = insertvalue %GuestOut %t240, i32 %t242, 8
  %t244 = getelementptr i8, ptr %host, i64 28
  %t245 = load i32, ptr %t244, align 4
  %t246 = insertvalue %GuestOut %t243, i32 %t245, 9
  %t247 = getelementptr i8, ptr %host, i64 32
  %t248 = load i32, ptr %t247, align 4
  %t249 = insertvalue %GuestOut %t246, i32 %t248, 10
  ret %GuestOut %t249
cs_lost_other:
  call void @lift_proto_sync_lost(ptr %host, i32 %t61, i32 2)
  %t250 = insertvalue %GuestOut zeroinitializer, i32 1, 0
  %t251 = insertvalue %GuestOut %t250, i32 0, 1
  %t252 = getelementptr i8, ptr %host, i64 0
  %t253 = load i32, ptr %t252, align 4
  %t254 = insertvalue %GuestOut %t251, i32 %t253, 2
  %t255 = getelementptr i8, ptr %host, i64 4
  %t256 = load i32, ptr %t255, align 4
  %t257 = insertvalue %GuestOut %t254, i32 %t256, 3
  %t258 = getelementptr i8, ptr %host, i64 8
  %t259 = load i32, ptr %t258, align 4
  %t260 = insertvalue %GuestOut %t257, i32 %t259, 4
  %t261 = getelementptr i8, ptr %host, i64 12
  %t262 = load i32, ptr %t261, align 4
  %t263 = insertvalue %GuestOut %t260, i32 %t262, 5
  %t264 = getelementptr i8, ptr %host, i64 16
  %t265 = load i32, ptr %t264, align 4
  %t266 = insertvalue %GuestOut %t263, i32 %t265, 6
  %t267 = getelementptr i8, ptr %host, i64 20
  %t268 = load i32, ptr %t267, align 4
  %t269 = insertvalue %GuestOut %t266, i32 %t268, 7
  %t270 = getelementptr i8, ptr %host, i64 24
  %t271 = load i32, ptr %t270, align 4
  %t272 = insertvalue %GuestOut %t269, i32 %t271, 8
  %t273 = getelementptr i8, ptr %host, i64 28
  %t274 = load i32, ptr %t273, align 4
  %t275 = insertvalue %GuestOut %t272, i32 %t274, 9
  %t276 = getelementptr i8, ptr %host, i64 32
  %t277 = load i32, ptr %t276, align 4
  %t278 = insertvalue %GuestOut %t275, i32 %t277, 10
  ret %GuestOut %t278
cs_done:
  %t279 = insertvalue %GuestOut zeroinitializer, i32 0, 0
  %t280 = insertvalue %GuestOut %t279, i32 0, 1
  %t281 = getelementptr i8, ptr %host, i64 0
  %t282 = load i32, ptr %t281, align 4
  %t283 = insertvalue %GuestOut %t280, i32 %t282, 2
  %t284 = getelementptr i8, ptr %host, i64 4
  %t285 = load i32, ptr %t284, align 4
  %t286 = insertvalue %GuestOut %t283, i32 %t285, 3
  %t287 = getelementptr i8, ptr %host, i64 8
  %t288 = load i32, ptr %t287, align 4
  %t289 = insertvalue %GuestOut %t286, i32 %t288, 4
  %t290 = getelementptr i8, ptr %host, i64 12
  %t291 = load i32, ptr %t290, align 4
  %t292 = insertvalue %GuestOut %t289, i32 %t291, 5
  %t293 = getelementptr i8, ptr %host, i64 16
  %t294 = load i32, ptr %t293, align 4
  %t295 = insertvalue %GuestOut %t292, i32 %t294, 6
  %t296 = getelementptr i8, ptr %host, i64 20
  %t297 = load i32, ptr %t296, align 4
  %t298 = insertvalue %GuestOut %t295, i32 %t297, 7
  %t299 = getelementptr i8, ptr %host, i64 24
  %t300 = load i32, ptr %t299, align 4
  %t301 = insertvalue %GuestOut %t298, i32 %t300, 8
  %t302 = getelementptr i8, ptr %host, i64 28
  %t303 = load i32, ptr %t302, align 4
  %t304 = insertvalue %GuestOut %t301, i32 %t303, 9
  %t305 = getelementptr i8, ptr %host, i64 32
  %t306 = load i32, ptr %t305, align 4
  %t307 = insertvalue %GuestOut %t304, i32 %t306, 10
  ret %GuestOut %t307
}

define i32 @lift_call_guest_sync_present() {
entry:
  ret i32 1
}

define %g_401000_out @g_401000_s(ptr %host, ptr %mem, i32 %ret_ea, %g_401000_in %ins) {
entry_pdabi:
  %st = getelementptr i8, ptr %host, i64 0
  %t358 = extractvalue %g_401000_in %ins, 0
  %t332 = extractvalue %g_401000_in %ins, 1
  %t359 = extractvalue %g_401000_in %ins, 2
  %t335 = extractvalue %g_401000_in %ins, 3
  %t321 = extractvalue %g_401000_in %ins, 4
  %t338 = extractvalue %g_401000_in %ins, 5
  %t340 = extractvalue %g_401000_in %ins, 6
  %t342 = extractvalue %g_401000_in %ins, 7
  %t344 = extractvalue %g_401000_in %ins, 8
  br label %bb_401000


bb_401000:
  %t309 = getelementptr i8, ptr %host, i64 272
  %t310 = load ptr, ptr %t309, align 8
  %t311 = getelementptr i8, ptr %t310, i64 52
  %t308 = load i32, ptr %t311, align 4
  %t312 = zext i32 %t308 to i64
  %t313 = getelementptr i8, ptr %mem, i64 %t312
  %t314 = load i32, ptr %t313, align 1
  %t316 = getelementptr i8, ptr %host, i64 272
  %t317 = load ptr, ptr %t316, align 8
  %t318 = getelementptr i8, ptr %t317, i64 52
  %t315 = load i32, ptr %t318, align 4
  %t319 = zext i32 %t315 to i64
  %t320 = getelementptr i8, ptr %mem, i64 %t319
  store i32 287454020, ptr %t320, align 1
  call void @lift_tick_host(ptr %host, i32 5)
  %t322 = zext i32 %t321 to i64
  %t323 = getelementptr i8, ptr %mem, i64 %t322
  %t324 = load i32, ptr %t323, align 1
  %t325 = add i32 %t321, 4
  %t326 = icmp eq i32 %t324, %ret_ea
  %t327 = or i32 %t324, -2147483648
  %t328 = select i1 %t326, i32 0, i32 %t327
  %t329 = icmp ne i32 %t328, 0
  br i1 %t329, label %pd_v1_commit_0, label %pd_v1_ok_0
pd_v1_ok_0:
  %t330 = getelementptr i8, ptr %st, i64 36
  store i32 %t324, ptr %t330, align 4
  br label %pd_v1_out_0
pd_v1_commit_0:
  %t331 = getelementptr i8, ptr %st, i64 0
  store i32 287454020, ptr %t331, align 4
  %t333 = getelementptr i8, ptr %st, i64 4
  store i32 %t332, ptr %t333, align 4
  %t334 = getelementptr i8, ptr %st, i64 8
  store i32 %t314, ptr %t334, align 4
  %t336 = getelementptr i8, ptr %st, i64 12
  store i32 %t335, ptr %t336, align 4
  %t337 = getelementptr i8, ptr %st, i64 16
  store i32 %t325, ptr %t337, align 4
  %t339 = getelementptr i8, ptr %st, i64 20
  store i32 %t338, ptr %t339, align 4
  %t341 = getelementptr i8, ptr %st, i64 24
  store i32 %t340, ptr %t341, align 4
  %t343 = getelementptr i8, ptr %st, i64 28
  store i32 %t342, ptr %t343, align 4
  %t345 = getelementptr i8, ptr %st, i64 32
  store i32 %t344, ptr %t345, align 4
  %t346 = getelementptr i8, ptr %st, i64 36
  store i32 %t324, ptr %t346, align 4
  br label %pd_v1_out_0
pd_v1_out_0:
  %t347 = insertvalue %g_401000_out zeroinitializer, i32 %t328, 0
  %t348 = insertvalue %g_401000_out %t347, i32 0, 1
  %t349 = insertvalue %g_401000_out %t348, i32 287454020, 2
  %t350 = insertvalue %g_401000_out %t349, i32 %t332, 3
  %t351 = insertvalue %g_401000_out %t350, i32 %t314, 4
  %t352 = insertvalue %g_401000_out %t351, i32 %t335, 5
  %t353 = insertvalue %g_401000_out %t352, i32 %t325, 6
  %t354 = insertvalue %g_401000_out %t353, i32 %t338, 7
  %t355 = insertvalue %g_401000_out %t354, i32 %t340, 8
  %t356 = insertvalue %g_401000_out %t355, i32 %t342, 9
  %t357 = insertvalue %g_401000_out %t356, i32 %t344, 10
  ret %g_401000_out %t357
}
define %GuestRet @g_401000(ptr %host, ptr %mem, i32 %ret_ea) {
entry:
  %t360 = getelementptr i8, ptr %host, i64 0
  %t361 = getelementptr i8, ptr %t360, i64 0
  %t362 = load i32, ptr %t361, align 4
  %t363 = getelementptr i8, ptr %t360, i64 4
  %t364 = load i32, ptr %t363, align 4
  %t365 = getelementptr i8, ptr %t360, i64 8
  %t366 = load i32, ptr %t365, align 4
  %t367 = getelementptr i8, ptr %t360, i64 12
  %t368 = load i32, ptr %t367, align 4
  %t369 = getelementptr i8, ptr %t360, i64 16
  %t370 = load i32, ptr %t369, align 4
  %t371 = getelementptr i8, ptr %t360, i64 20
  %t372 = load i32, ptr %t371, align 4
  %t373 = getelementptr i8, ptr %t360, i64 24
  %t374 = load i32, ptr %t373, align 4
  %t375 = getelementptr i8, ptr %t360, i64 28
  %t376 = load i32, ptr %t375, align 4
  %t377 = getelementptr i8, ptr %t360, i64 32
  %t378 = load i32, ptr %t377, align 4
  %t379 = insertvalue %g_401000_in zeroinitializer, i32 %t362, 0
  %t380 = insertvalue %g_401000_in %t379, i32 %t364, 1
  %t381 = insertvalue %g_401000_in %t380, i32 %t366, 2
  %t382 = insertvalue %g_401000_in %t381, i32 %t368, 3
  %t383 = insertvalue %g_401000_in %t382, i32 %t370, 4
  %t384 = insertvalue %g_401000_in %t383, i32 %t372, 5
  %t385 = insertvalue %g_401000_in %t384, i32 %t374, 6
  %t386 = insertvalue %g_401000_in %t385, i32 %t376, 7
  %t387 = insertvalue %g_401000_in %t386, i32 %t378, 8
  %t388 = call %g_401000_out @g_401000_s(ptr %host, ptr %mem, i32 %ret_ea, %g_401000_in %t387)
  %t389 = extractvalue %g_401000_out %t388, 0
  %t390 = extractvalue %g_401000_out %t388, 1
  %t391 = icmp ne i32 %t389, 0
  br i1 %t391, label %th_ret, label %th_live
th_live:
  %t392 = extractvalue %g_401000_out %t388, 2
  %t393 = getelementptr i8, ptr %t360, i64 0
  store i32 %t392, ptr %t393, align 4
  %t394 = extractvalue %g_401000_out %t388, 3
  %t395 = getelementptr i8, ptr %t360, i64 4
  store i32 %t394, ptr %t395, align 4
  %t396 = extractvalue %g_401000_out %t388, 4
  %t397 = getelementptr i8, ptr %t360, i64 8
  store i32 %t396, ptr %t397, align 4
  %t398 = extractvalue %g_401000_out %t388, 5
  %t399 = getelementptr i8, ptr %t360, i64 12
  store i32 %t398, ptr %t399, align 4
  %t400 = extractvalue %g_401000_out %t388, 6
  %t401 = getelementptr i8, ptr %t360, i64 16
  store i32 %t400, ptr %t401, align 4
  %t402 = extractvalue %g_401000_out %t388, 7
  %t403 = getelementptr i8, ptr %t360, i64 20
  store i32 %t402, ptr %t403, align 4
  %t404 = extractvalue %g_401000_out %t388, 8
  %t405 = getelementptr i8, ptr %t360, i64 24
  store i32 %t404, ptr %t405, align 4
  %t406 = extractvalue %g_401000_out %t388, 9
  %t407 = getelementptr i8, ptr %t360, i64 28
  store i32 %t406, ptr %t407, align 4
  %t408 = extractvalue %g_401000_out %t388, 10
  %t409 = getelementptr i8, ptr %t360, i64 32
  store i32 %t408, ptr %t409, align 4
  br label %th_ret
th_ret:
  %t410 = insertvalue %GuestRet zeroinitializer, i32 %t389, 0
  %t411 = insertvalue %GuestRet %t410, i32 %t390, 1
  ret %GuestRet %t411
}

define i32 @lift_cc_401000(ptr %cpu, ptr %mem, i32 %ea) {
entry:
  %t412 = icmp eq i32 %ea, 4198400
  br i1 %t412, label %pd_go, label %pd_old
pd_old:
  %t413 = call i32 @lift_old_401000(ptr %cpu, ptr %mem, i32 %ea)
  ret i32 %t413
pd_go:
  %t414 = call ptr @lift_proto_host(ptr %cpu)
  %t415 = getelementptr i8, ptr %cpu, i64 0
  %t416 = load i32, ptr %t415, align 4
  %t417 = getelementptr i8, ptr %t414, i64 0
  store i32 %t416, ptr %t417, align 4
  %t418 = getelementptr i8, ptr %cpu, i64 4
  %t419 = load i32, ptr %t418, align 4
  %t420 = getelementptr i8, ptr %t414, i64 4
  store i32 %t419, ptr %t420, align 4
  %t421 = getelementptr i8, ptr %cpu, i64 8
  %t422 = load i32, ptr %t421, align 4
  %t423 = getelementptr i8, ptr %t414, i64 8
  store i32 %t422, ptr %t423, align 4
  %t424 = getelementptr i8, ptr %cpu, i64 12
  %t425 = load i32, ptr %t424, align 4
  %t426 = getelementptr i8, ptr %t414, i64 12
  store i32 %t425, ptr %t426, align 4
  %t427 = getelementptr i8, ptr %cpu, i64 16
  %t428 = load i32, ptr %t427, align 4
  %t429 = getelementptr i8, ptr %t414, i64 16
  store i32 %t428, ptr %t429, align 4
  %t430 = getelementptr i8, ptr %cpu, i64 20
  %t431 = load i32, ptr %t430, align 4
  %t432 = getelementptr i8, ptr %t414, i64 20
  store i32 %t431, ptr %t432, align 4
  %t433 = getelementptr i8, ptr %cpu, i64 24
  %t434 = load i32, ptr %t433, align 4
  %t435 = getelementptr i8, ptr %t414, i64 24
  store i32 %t434, ptr %t435, align 4
  %t436 = getelementptr i8, ptr %cpu, i64 28
  %t437 = load i32, ptr %t436, align 4
  %t438 = getelementptr i8, ptr %t414, i64 28
  store i32 %t437, ptr %t438, align 4
  %t439 = getelementptr i8, ptr %cpu, i64 32
  %t440 = load i32, ptr %t439, align 4
  %t441 = getelementptr i8, ptr %t414, i64 32
  store i32 %t440, ptr %t441, align 4
  %t443 = getelementptr i8, ptr %cpu, i64 16
  %t442 = load i32, ptr %t443, align 4
  %t444 = zext i32 %t442 to i64
  %t445 = getelementptr i8, ptr %mem, i64 %t444
  %t446 = load i32, ptr %t445, align 4
  %t447 = call %GuestRet @lift_enter(ptr %t414, ptr %mem, i32 %t446, i32 %ea)
  %t448 = extractvalue %GuestRet %t447, 0
  %t449 = extractvalue %GuestRet %t447, 1
  %t450 = icmp eq i32 %t448, 1073741824
  br i1 %t450, label %pd_handoff, label %pd_check_bail
pd_handoff:
  %t451 = getelementptr i8, ptr %t414, i64 0
  %t452 = load i32, ptr %t451, align 4
  %t453 = getelementptr i8, ptr %cpu, i64 0
  store i32 %t452, ptr %t453, align 4
  %t454 = getelementptr i8, ptr %t414, i64 4
  %t455 = load i32, ptr %t454, align 4
  %t456 = getelementptr i8, ptr %cpu, i64 4
  store i32 %t455, ptr %t456, align 4
  %t457 = getelementptr i8, ptr %t414, i64 8
  %t458 = load i32, ptr %t457, align 4
  %t459 = getelementptr i8, ptr %cpu, i64 8
  store i32 %t458, ptr %t459, align 4
  %t460 = getelementptr i8, ptr %t414, i64 12
  %t461 = load i32, ptr %t460, align 4
  %t462 = getelementptr i8, ptr %cpu, i64 12
  store i32 %t461, ptr %t462, align 4
  %t463 = getelementptr i8, ptr %t414, i64 16
  %t464 = load i32, ptr %t463, align 4
  %t465 = getelementptr i8, ptr %cpu, i64 16
  store i32 %t464, ptr %t465, align 4
  %t466 = getelementptr i8, ptr %t414, i64 20
  %t467 = load i32, ptr %t466, align 4
  %t468 = getelementptr i8, ptr %cpu, i64 20
  store i32 %t467, ptr %t468, align 4
  %t469 = getelementptr i8, ptr %t414, i64 24
  %t470 = load i32, ptr %t469, align 4
  %t471 = getelementptr i8, ptr %cpu, i64 24
  store i32 %t470, ptr %t471, align 4
  %t472 = getelementptr i8, ptr %t414, i64 28
  %t473 = load i32, ptr %t472, align 4
  %t474 = getelementptr i8, ptr %cpu, i64 28
  store i32 %t473, ptr %t474, align 4
  %t475 = getelementptr i8, ptr %t414, i64 32
  %t476 = load i32, ptr %t475, align 4
  %t477 = getelementptr i8, ptr %cpu, i64 32
  store i32 %t476, ptr %t477, align 4
  %t478 = getelementptr i8, ptr %t414, i64 36
  %t479 = load i32, ptr %t478, align 4
  %t480 = getelementptr i8, ptr %cpu, i64 36
  store i32 %t479, ptr %t480, align 4
  ret i32 %t449
pd_check_bail:
  %t481 = icmp slt i32 %t448, 0
  br i1 %t481, label %pd_bail, label %pd_notbail
pd_bail:
  %t482 = getelementptr i8, ptr %t414, i64 0
  %t483 = load i32, ptr %t482, align 4
  %t484 = getelementptr i8, ptr %cpu, i64 0
  store i32 %t483, ptr %t484, align 4
  %t485 = getelementptr i8, ptr %t414, i64 4
  %t486 = load i32, ptr %t485, align 4
  %t487 = getelementptr i8, ptr %cpu, i64 4
  store i32 %t486, ptr %t487, align 4
  %t488 = getelementptr i8, ptr %t414, i64 8
  %t489 = load i32, ptr %t488, align 4
  %t490 = getelementptr i8, ptr %cpu, i64 8
  store i32 %t489, ptr %t490, align 4
  %t491 = getelementptr i8, ptr %t414, i64 12
  %t492 = load i32, ptr %t491, align 4
  %t493 = getelementptr i8, ptr %cpu, i64 12
  store i32 %t492, ptr %t493, align 4
  %t494 = getelementptr i8, ptr %t414, i64 16
  %t495 = load i32, ptr %t494, align 4
  %t496 = getelementptr i8, ptr %cpu, i64 16
  store i32 %t495, ptr %t496, align 4
  %t497 = getelementptr i8, ptr %t414, i64 20
  %t498 = load i32, ptr %t497, align 4
  %t499 = getelementptr i8, ptr %cpu, i64 20
  store i32 %t498, ptr %t499, align 4
  %t500 = getelementptr i8, ptr %t414, i64 24
  %t501 = load i32, ptr %t500, align 4
  %t502 = getelementptr i8, ptr %cpu, i64 24
  store i32 %t501, ptr %t502, align 4
  %t503 = getelementptr i8, ptr %t414, i64 28
  %t504 = load i32, ptr %t503, align 4
  %t505 = getelementptr i8, ptr %cpu, i64 28
  store i32 %t504, ptr %t505, align 4
  %t506 = getelementptr i8, ptr %t414, i64 32
  %t507 = load i32, ptr %t506, align 4
  %t508 = getelementptr i8, ptr %cpu, i64 32
  store i32 %t507, ptr %t508, align 4
  %t509 = getelementptr i8, ptr %t414, i64 36
  %t510 = load i32, ptr %t509, align 4
  %t511 = getelementptr i8, ptr %cpu, i64 36
  store i32 %t510, ptr %t511, align 4
  %t512 = and i32 %t448, 2147483647
  ret i32 %t512
pd_notbail:
  %t513 = icmp eq i32 %t448, 0
  br i1 %t513, label %pd_ok, label %pd_halt
pd_ok:
  %t514 = getelementptr i8, ptr %t414, i64 0
  %t515 = load i32, ptr %t514, align 4
  %t516 = getelementptr i8, ptr %cpu, i64 0
  store i32 %t515, ptr %t516, align 4
  %t517 = getelementptr i8, ptr %t414, i64 4
  %t518 = load i32, ptr %t517, align 4
  %t519 = getelementptr i8, ptr %cpu, i64 4
  store i32 %t518, ptr %t519, align 4
  %t520 = getelementptr i8, ptr %t414, i64 8
  %t521 = load i32, ptr %t520, align 4
  %t522 = getelementptr i8, ptr %cpu, i64 8
  store i32 %t521, ptr %t522, align 4
  %t523 = getelementptr i8, ptr %t414, i64 12
  %t524 = load i32, ptr %t523, align 4
  %t525 = getelementptr i8, ptr %cpu, i64 12
  store i32 %t524, ptr %t525, align 4
  %t526 = getelementptr i8, ptr %t414, i64 16
  %t527 = load i32, ptr %t526, align 4
  %t528 = getelementptr i8, ptr %cpu, i64 16
  store i32 %t527, ptr %t528, align 4
  %t529 = getelementptr i8, ptr %t414, i64 20
  %t530 = load i32, ptr %t529, align 4
  %t531 = getelementptr i8, ptr %cpu, i64 20
  store i32 %t530, ptr %t531, align 4
  %t532 = getelementptr i8, ptr %t414, i64 24
  %t533 = load i32, ptr %t532, align 4
  %t534 = getelementptr i8, ptr %cpu, i64 24
  store i32 %t533, ptr %t534, align 4
  %t535 = getelementptr i8, ptr %t414, i64 28
  %t536 = load i32, ptr %t535, align 4
  %t537 = getelementptr i8, ptr %cpu, i64 28
  store i32 %t536, ptr %t537, align 4
  %t538 = getelementptr i8, ptr %t414, i64 32
  %t539 = load i32, ptr %t538, align 4
  %t540 = getelementptr i8, ptr %cpu, i64 32
  store i32 %t539, ptr %t540, align 4
  %t541 = getelementptr i8, ptr %t414, i64 36
  %t542 = load i32, ptr %t541, align 4
  %t543 = getelementptr i8, ptr %cpu, i64 36
  store i32 %t542, ptr %t543, align 4
  ret i32 %t542
pd_halt:
  %t544 = getelementptr i8, ptr %t414, i64 0
  %t545 = load i32, ptr %t544, align 4
  %t546 = getelementptr i8, ptr %cpu, i64 0
  store i32 %t545, ptr %t546, align 4
  %t547 = getelementptr i8, ptr %t414, i64 4
  %t548 = load i32, ptr %t547, align 4
  %t549 = getelementptr i8, ptr %cpu, i64 4
  store i32 %t548, ptr %t549, align 4
  %t550 = getelementptr i8, ptr %t414, i64 8
  %t551 = load i32, ptr %t550, align 4
  %t552 = getelementptr i8, ptr %cpu, i64 8
  store i32 %t551, ptr %t552, align 4
  %t553 = getelementptr i8, ptr %t414, i64 12
  %t554 = load i32, ptr %t553, align 4
  %t555 = getelementptr i8, ptr %cpu, i64 12
  store i32 %t554, ptr %t555, align 4
  %t556 = getelementptr i8, ptr %t414, i64 16
  %t557 = load i32, ptr %t556, align 4
  %t558 = getelementptr i8, ptr %cpu, i64 16
  store i32 %t557, ptr %t558, align 4
  %t559 = getelementptr i8, ptr %t414, i64 20
  %t560 = load i32, ptr %t559, align 4
  %t561 = getelementptr i8, ptr %cpu, i64 20
  store i32 %t560, ptr %t561, align 4
  %t562 = getelementptr i8, ptr %t414, i64 24
  %t563 = load i32, ptr %t562, align 4
  %t564 = getelementptr i8, ptr %cpu, i64 24
  store i32 %t563, ptr %t564, align 4
  %t565 = getelementptr i8, ptr %t414, i64 28
  %t566 = load i32, ptr %t565, align 4
  %t567 = getelementptr i8, ptr %cpu, i64 28
  store i32 %t566, ptr %t567, align 4
  %t568 = getelementptr i8, ptr %t414, i64 32
  %t569 = load i32, ptr %t568, align 4
  %t570 = getelementptr i8, ptr %cpu, i64 32
  store i32 %t569, ptr %t570, align 4
  %t571 = getelementptr i8, ptr %t414, i64 36
  %t572 = load i32, ptr %t571, align 4
  %t573 = getelementptr i8, ptr %cpu, i64 36
  store i32 %t572, ptr %t573, align 4
  ret i32 -2
}

; P2b v1 proto-dabi: root=401000 live-in=9 live-out=9 full-host-copies=0 cross-component-exits=none


define i32 @lift_old_401100(ptr %cpu, ptr %mem, i32 %ea) {
entry:
  %st = getelementptr i8, ptr %cpu, i64 0
  %t0 = getelementptr i8, ptr %cpu, i64 1664
  switch i32 %ea, label %bad [
    i32 4198656, label %bb_401100
  ]

bad:
  call void @llvm.trap()
  unreachable

bb_401100:
  %t1 = load i64, ptr %t0, align 8
  %t2 = add i64 %t1, 1
  store i64 %t2, ptr %t0, align 8
  %t3 = getelementptr i8, ptr %st, i64 16
  %t4 = load i32, ptr %t3, align 4
  %t5 = zext i32 %t4 to i64
  %t6 = getelementptr i8, ptr %mem, i64 %t5
  %t7 = load i32, ptr %t6, align 1
  %t8 = add i32 %t4, 4
  store i32 %t8, ptr %t3, align 4
  ret i32 %t7
}

define %g_401100_out @g_401100_s(ptr %host, ptr %mem, i32 %ret_ea, %g_401100_in %ins) {
entry_pdabi:
  %st = getelementptr i8, ptr %host, i64 0
  %t10 = extractvalue %g_401100_in %ins, 0
  %t12 = extractvalue %g_401100_in %ins, 1
  %t14 = extractvalue %g_401100_in %ins, 2
  %t16 = extractvalue %g_401100_in %ins, 3
  %t0 = extractvalue %g_401100_in %ins, 4
  %t19 = extractvalue %g_401100_in %ins, 5
  %t21 = extractvalue %g_401100_in %ins, 6
  %t23 = extractvalue %g_401100_in %ins, 7
  %t25 = extractvalue %g_401100_in %ins, 8
  br label %bb_401100


bb_401100:
  call void @lift_tick_host(ptr %host, i32 1)
  %t1 = zext i32 %t0 to i64
  %t2 = getelementptr i8, ptr %mem, i64 %t1
  %t3 = load i32, ptr %t2, align 1
  %t4 = add i32 %t0, 4
  %t5 = icmp eq i32 %t3, %ret_ea
  %t6 = or i32 %t3, -2147483648
  %t7 = select i1 %t5, i32 0, i32 %t6
  %t8 = icmp ne i32 %t7, 0
  br i1 %t8, label %pd_v1_commit_0, label %pd_v1_ok_0
pd_v1_ok_0:
  %t9 = getelementptr i8, ptr %st, i64 36
  store i32 %t3, ptr %t9, align 4
  br label %pd_v1_out_0
pd_v1_commit_0:
  %t11 = getelementptr i8, ptr %st, i64 0
  store i32 %t10, ptr %t11, align 4
  %t13 = getelementptr i8, ptr %st, i64 4
  store i32 %t12, ptr %t13, align 4
  %t15 = getelementptr i8, ptr %st, i64 8
  store i32 %t14, ptr %t15, align 4
  %t17 = getelementptr i8, ptr %st, i64 12
  store i32 %t16, ptr %t17, align 4
  %t18 = getelementptr i8, ptr %st, i64 16
  store i32 %t4, ptr %t18, align 4
  %t20 = getelementptr i8, ptr %st, i64 20
  store i32 %t19, ptr %t20, align 4
  %t22 = getelementptr i8, ptr %st, i64 24
  store i32 %t21, ptr %t22, align 4
  %t24 = getelementptr i8, ptr %st, i64 28
  store i32 %t23, ptr %t24, align 4
  %t26 = getelementptr i8, ptr %st, i64 32
  store i32 %t25, ptr %t26, align 4
  %t27 = getelementptr i8, ptr %st, i64 36
  store i32 %t3, ptr %t27, align 4
  br label %pd_v1_out_0
pd_v1_out_0:
  %t28 = insertvalue %g_401100_out zeroinitializer, i32 %t7, 0
  %t29 = insertvalue %g_401100_out %t28, i32 0, 1
  %t30 = insertvalue %g_401100_out %t29, i32 %t10, 2
  %t31 = insertvalue %g_401100_out %t30, i32 %t12, 3
  %t32 = insertvalue %g_401100_out %t31, i32 %t14, 4
  %t33 = insertvalue %g_401100_out %t32, i32 %t16, 5
  %t34 = insertvalue %g_401100_out %t33, i32 %t4, 6
  %t35 = insertvalue %g_401100_out %t34, i32 %t19, 7
  %t36 = insertvalue %g_401100_out %t35, i32 %t21, 8
  %t37 = insertvalue %g_401100_out %t36, i32 %t23, 9
  %t38 = insertvalue %g_401100_out %t37, i32 %t25, 10
  ret %g_401100_out %t38
}
define %GuestRet @g_401100(ptr %host, ptr %mem, i32 %ret_ea) {
entry:
  %t39 = getelementptr i8, ptr %host, i64 0
  %t40 = getelementptr i8, ptr %t39, i64 0
  %t41 = load i32, ptr %t40, align 4
  %t42 = getelementptr i8, ptr %t39, i64 4
  %t43 = load i32, ptr %t42, align 4
  %t44 = getelementptr i8, ptr %t39, i64 8
  %t45 = load i32, ptr %t44, align 4
  %t46 = getelementptr i8, ptr %t39, i64 12
  %t47 = load i32, ptr %t46, align 4
  %t48 = getelementptr i8, ptr %t39, i64 16
  %t49 = load i32, ptr %t48, align 4
  %t50 = getelementptr i8, ptr %t39, i64 20
  %t51 = load i32, ptr %t50, align 4
  %t52 = getelementptr i8, ptr %t39, i64 24
  %t53 = load i32, ptr %t52, align 4
  %t54 = getelementptr i8, ptr %t39, i64 28
  %t55 = load i32, ptr %t54, align 4
  %t56 = getelementptr i8, ptr %t39, i64 32
  %t57 = load i32, ptr %t56, align 4
  %t58 = insertvalue %g_401100_in zeroinitializer, i32 %t41, 0
  %t59 = insertvalue %g_401100_in %t58, i32 %t43, 1
  %t60 = insertvalue %g_401100_in %t59, i32 %t45, 2
  %t61 = insertvalue %g_401100_in %t60, i32 %t47, 3
  %t62 = insertvalue %g_401100_in %t61, i32 %t49, 4
  %t63 = insertvalue %g_401100_in %t62, i32 %t51, 5
  %t64 = insertvalue %g_401100_in %t63, i32 %t53, 6
  %t65 = insertvalue %g_401100_in %t64, i32 %t55, 7
  %t66 = insertvalue %g_401100_in %t65, i32 %t57, 8
  %t67 = call %g_401100_out @g_401100_s(ptr %host, ptr %mem, i32 %ret_ea, %g_401100_in %t66)
  %t68 = extractvalue %g_401100_out %t67, 0
  %t69 = extractvalue %g_401100_out %t67, 1
  %t70 = icmp ne i32 %t68, 0
  br i1 %t70, label %th_ret, label %th_live
th_live:
  %t71 = extractvalue %g_401100_out %t67, 2
  %t72 = getelementptr i8, ptr %t39, i64 0
  store i32 %t71, ptr %t72, align 4
  %t73 = extractvalue %g_401100_out %t67, 3
  %t74 = getelementptr i8, ptr %t39, i64 4
  store i32 %t73, ptr %t74, align 4
  %t75 = extractvalue %g_401100_out %t67, 4
  %t76 = getelementptr i8, ptr %t39, i64 8
  store i32 %t75, ptr %t76, align 4
  %t77 = extractvalue %g_401100_out %t67, 5
  %t78 = getelementptr i8, ptr %t39, i64 12
  store i32 %t77, ptr %t78, align 4
  %t79 = extractvalue %g_401100_out %t67, 6
  %t80 = getelementptr i8, ptr %t39, i64 16
  store i32 %t79, ptr %t80, align 4
  %t81 = extractvalue %g_401100_out %t67, 7
  %t82 = getelementptr i8, ptr %t39, i64 20
  store i32 %t81, ptr %t82, align 4
  %t83 = extractvalue %g_401100_out %t67, 8
  %t84 = getelementptr i8, ptr %t39, i64 24
  store i32 %t83, ptr %t84, align 4
  %t85 = extractvalue %g_401100_out %t67, 9
  %t86 = getelementptr i8, ptr %t39, i64 28
  store i32 %t85, ptr %t86, align 4
  %t87 = extractvalue %g_401100_out %t67, 10
  %t88 = getelementptr i8, ptr %t39, i64 32
  store i32 %t87, ptr %t88, align 4
  br label %th_ret
th_ret:
  %t89 = insertvalue %GuestRet zeroinitializer, i32 %t68, 0
  %t90 = insertvalue %GuestRet %t89, i32 %t69, 1
  ret %GuestRet %t90
}

define i32 @lift_cc_401100(ptr %cpu, ptr %mem, i32 %ea) {
entry:
  %t91 = icmp eq i32 %ea, 4198656
  br i1 %t91, label %pd_go, label %pd_old
pd_old:
  %t92 = call i32 @lift_old_401100(ptr %cpu, ptr %mem, i32 %ea)
  ret i32 %t92
pd_go:
  %t93 = call ptr @lift_proto_host(ptr %cpu)
  %t94 = getelementptr i8, ptr %cpu, i64 0
  %t95 = load i32, ptr %t94, align 4
  %t96 = getelementptr i8, ptr %t93, i64 0
  store i32 %t95, ptr %t96, align 4
  %t97 = getelementptr i8, ptr %cpu, i64 4
  %t98 = load i32, ptr %t97, align 4
  %t99 = getelementptr i8, ptr %t93, i64 4
  store i32 %t98, ptr %t99, align 4
  %t100 = getelementptr i8, ptr %cpu, i64 8
  %t101 = load i32, ptr %t100, align 4
  %t102 = getelementptr i8, ptr %t93, i64 8
  store i32 %t101, ptr %t102, align 4
  %t103 = getelementptr i8, ptr %cpu, i64 12
  %t104 = load i32, ptr %t103, align 4
  %t105 = getelementptr i8, ptr %t93, i64 12
  store i32 %t104, ptr %t105, align 4
  %t106 = getelementptr i8, ptr %cpu, i64 16
  %t107 = load i32, ptr %t106, align 4
  %t108 = getelementptr i8, ptr %t93, i64 16
  store i32 %t107, ptr %t108, align 4
  %t109 = getelementptr i8, ptr %cpu, i64 20
  %t110 = load i32, ptr %t109, align 4
  %t111 = getelementptr i8, ptr %t93, i64 20
  store i32 %t110, ptr %t111, align 4
  %t112 = getelementptr i8, ptr %cpu, i64 24
  %t113 = load i32, ptr %t112, align 4
  %t114 = getelementptr i8, ptr %t93, i64 24
  store i32 %t113, ptr %t114, align 4
  %t115 = getelementptr i8, ptr %cpu, i64 28
  %t116 = load i32, ptr %t115, align 4
  %t117 = getelementptr i8, ptr %t93, i64 28
  store i32 %t116, ptr %t117, align 4
  %t118 = getelementptr i8, ptr %cpu, i64 32
  %t119 = load i32, ptr %t118, align 4
  %t120 = getelementptr i8, ptr %t93, i64 32
  store i32 %t119, ptr %t120, align 4
  %t122 = getelementptr i8, ptr %cpu, i64 16
  %t121 = load i32, ptr %t122, align 4
  %t123 = zext i32 %t121 to i64
  %t124 = getelementptr i8, ptr %mem, i64 %t123
  %t125 = load i32, ptr %t124, align 4
  %t126 = call %GuestRet @lift_enter(ptr %t93, ptr %mem, i32 %t125, i32 %ea)
  %t127 = extractvalue %GuestRet %t126, 0
  %t128 = extractvalue %GuestRet %t126, 1
  %t129 = icmp eq i32 %t127, 1073741824
  br i1 %t129, label %pd_handoff, label %pd_check_bail
pd_handoff:
  %t130 = getelementptr i8, ptr %t93, i64 0
  %t131 = load i32, ptr %t130, align 4
  %t132 = getelementptr i8, ptr %cpu, i64 0
  store i32 %t131, ptr %t132, align 4
  %t133 = getelementptr i8, ptr %t93, i64 4
  %t134 = load i32, ptr %t133, align 4
  %t135 = getelementptr i8, ptr %cpu, i64 4
  store i32 %t134, ptr %t135, align 4
  %t136 = getelementptr i8, ptr %t93, i64 8
  %t137 = load i32, ptr %t136, align 4
  %t138 = getelementptr i8, ptr %cpu, i64 8
  store i32 %t137, ptr %t138, align 4
  %t139 = getelementptr i8, ptr %t93, i64 12
  %t140 = load i32, ptr %t139, align 4
  %t141 = getelementptr i8, ptr %cpu, i64 12
  store i32 %t140, ptr %t141, align 4
  %t142 = getelementptr i8, ptr %t93, i64 16
  %t143 = load i32, ptr %t142, align 4
  %t144 = getelementptr i8, ptr %cpu, i64 16
  store i32 %t143, ptr %t144, align 4
  %t145 = getelementptr i8, ptr %t93, i64 20
  %t146 = load i32, ptr %t145, align 4
  %t147 = getelementptr i8, ptr %cpu, i64 20
  store i32 %t146, ptr %t147, align 4
  %t148 = getelementptr i8, ptr %t93, i64 24
  %t149 = load i32, ptr %t148, align 4
  %t150 = getelementptr i8, ptr %cpu, i64 24
  store i32 %t149, ptr %t150, align 4
  %t151 = getelementptr i8, ptr %t93, i64 28
  %t152 = load i32, ptr %t151, align 4
  %t153 = getelementptr i8, ptr %cpu, i64 28
  store i32 %t152, ptr %t153, align 4
  %t154 = getelementptr i8, ptr %t93, i64 32
  %t155 = load i32, ptr %t154, align 4
  %t156 = getelementptr i8, ptr %cpu, i64 32
  store i32 %t155, ptr %t156, align 4
  %t157 = getelementptr i8, ptr %t93, i64 36
  %t158 = load i32, ptr %t157, align 4
  %t159 = getelementptr i8, ptr %cpu, i64 36
  store i32 %t158, ptr %t159, align 4
  ret i32 %t128
pd_check_bail:
  %t160 = icmp slt i32 %t127, 0
  br i1 %t160, label %pd_bail, label %pd_notbail
pd_bail:
  %t161 = getelementptr i8, ptr %t93, i64 0
  %t162 = load i32, ptr %t161, align 4
  %t163 = getelementptr i8, ptr %cpu, i64 0
  store i32 %t162, ptr %t163, align 4
  %t164 = getelementptr i8, ptr %t93, i64 4
  %t165 = load i32, ptr %t164, align 4
  %t166 = getelementptr i8, ptr %cpu, i64 4
  store i32 %t165, ptr %t166, align 4
  %t167 = getelementptr i8, ptr %t93, i64 8
  %t168 = load i32, ptr %t167, align 4
  %t169 = getelementptr i8, ptr %cpu, i64 8
  store i32 %t168, ptr %t169, align 4
  %t170 = getelementptr i8, ptr %t93, i64 12
  %t171 = load i32, ptr %t170, align 4
  %t172 = getelementptr i8, ptr %cpu, i64 12
  store i32 %t171, ptr %t172, align 4
  %t173 = getelementptr i8, ptr %t93, i64 16
  %t174 = load i32, ptr %t173, align 4
  %t175 = getelementptr i8, ptr %cpu, i64 16
  store i32 %t174, ptr %t175, align 4
  %t176 = getelementptr i8, ptr %t93, i64 20
  %t177 = load i32, ptr %t176, align 4
  %t178 = getelementptr i8, ptr %cpu, i64 20
  store i32 %t177, ptr %t178, align 4
  %t179 = getelementptr i8, ptr %t93, i64 24
  %t180 = load i32, ptr %t179, align 4
  %t181 = getelementptr i8, ptr %cpu, i64 24
  store i32 %t180, ptr %t181, align 4
  %t182 = getelementptr i8, ptr %t93, i64 28
  %t183 = load i32, ptr %t182, align 4
  %t184 = getelementptr i8, ptr %cpu, i64 28
  store i32 %t183, ptr %t184, align 4
  %t185 = getelementptr i8, ptr %t93, i64 32
  %t186 = load i32, ptr %t185, align 4
  %t187 = getelementptr i8, ptr %cpu, i64 32
  store i32 %t186, ptr %t187, align 4
  %t188 = getelementptr i8, ptr %t93, i64 36
  %t189 = load i32, ptr %t188, align 4
  %t190 = getelementptr i8, ptr %cpu, i64 36
  store i32 %t189, ptr %t190, align 4
  %t191 = and i32 %t127, 2147483647
  ret i32 %t191
pd_notbail:
  %t192 = icmp eq i32 %t127, 0
  br i1 %t192, label %pd_ok, label %pd_halt
pd_ok:
  %t193 = getelementptr i8, ptr %t93, i64 0
  %t194 = load i32, ptr %t193, align 4
  %t195 = getelementptr i8, ptr %cpu, i64 0
  store i32 %t194, ptr %t195, align 4
  %t196 = getelementptr i8, ptr %t93, i64 4
  %t197 = load i32, ptr %t196, align 4
  %t198 = getelementptr i8, ptr %cpu, i64 4
  store i32 %t197, ptr %t198, align 4
  %t199 = getelementptr i8, ptr %t93, i64 8
  %t200 = load i32, ptr %t199, align 4
  %t201 = getelementptr i8, ptr %cpu, i64 8
  store i32 %t200, ptr %t201, align 4
  %t202 = getelementptr i8, ptr %t93, i64 12
  %t203 = load i32, ptr %t202, align 4
  %t204 = getelementptr i8, ptr %cpu, i64 12
  store i32 %t203, ptr %t204, align 4
  %t205 = getelementptr i8, ptr %t93, i64 16
  %t206 = load i32, ptr %t205, align 4
  %t207 = getelementptr i8, ptr %cpu, i64 16
  store i32 %t206, ptr %t207, align 4
  %t208 = getelementptr i8, ptr %t93, i64 20
  %t209 = load i32, ptr %t208, align 4
  %t210 = getelementptr i8, ptr %cpu, i64 20
  store i32 %t209, ptr %t210, align 4
  %t211 = getelementptr i8, ptr %t93, i64 24
  %t212 = load i32, ptr %t211, align 4
  %t213 = getelementptr i8, ptr %cpu, i64 24
  store i32 %t212, ptr %t213, align 4
  %t214 = getelementptr i8, ptr %t93, i64 28
  %t215 = load i32, ptr %t214, align 4
  %t216 = getelementptr i8, ptr %cpu, i64 28
  store i32 %t215, ptr %t216, align 4
  %t217 = getelementptr i8, ptr %t93, i64 32
  %t218 = load i32, ptr %t217, align 4
  %t219 = getelementptr i8, ptr %cpu, i64 32
  store i32 %t218, ptr %t219, align 4
  %t220 = getelementptr i8, ptr %t93, i64 36
  %t221 = load i32, ptr %t220, align 4
  %t222 = getelementptr i8, ptr %cpu, i64 36
  store i32 %t221, ptr %t222, align 4
  ret i32 %t221
pd_halt:
  %t223 = getelementptr i8, ptr %t93, i64 0
  %t224 = load i32, ptr %t223, align 4
  %t225 = getelementptr i8, ptr %cpu, i64 0
  store i32 %t224, ptr %t225, align 4
  %t226 = getelementptr i8, ptr %t93, i64 4
  %t227 = load i32, ptr %t226, align 4
  %t228 = getelementptr i8, ptr %cpu, i64 4
  store i32 %t227, ptr %t228, align 4
  %t229 = getelementptr i8, ptr %t93, i64 8
  %t230 = load i32, ptr %t229, align 4
  %t231 = getelementptr i8, ptr %cpu, i64 8
  store i32 %t230, ptr %t231, align 4
  %t232 = getelementptr i8, ptr %t93, i64 12
  %t233 = load i32, ptr %t232, align 4
  %t234 = getelementptr i8, ptr %cpu, i64 12
  store i32 %t233, ptr %t234, align 4
  %t235 = getelementptr i8, ptr %t93, i64 16
  %t236 = load i32, ptr %t235, align 4
  %t237 = getelementptr i8, ptr %cpu, i64 16
  store i32 %t236, ptr %t237, align 4
  %t238 = getelementptr i8, ptr %t93, i64 20
  %t239 = load i32, ptr %t238, align 4
  %t240 = getelementptr i8, ptr %cpu, i64 20
  store i32 %t239, ptr %t240, align 4
  %t241 = getelementptr i8, ptr %t93, i64 24
  %t242 = load i32, ptr %t241, align 4
  %t243 = getelementptr i8, ptr %cpu, i64 24
  store i32 %t242, ptr %t243, align 4
  %t244 = getelementptr i8, ptr %t93, i64 28
  %t245 = load i32, ptr %t244, align 4
  %t246 = getelementptr i8, ptr %cpu, i64 28
  store i32 %t245, ptr %t246, align 4
  %t247 = getelementptr i8, ptr %t93, i64 32
  %t248 = load i32, ptr %t247, align 4
  %t249 = getelementptr i8, ptr %cpu, i64 32
  store i32 %t248, ptr %t249, align 4
  %t250 = getelementptr i8, ptr %t93, i64 36
  %t251 = load i32, ptr %t250, align 4
  %t252 = getelementptr i8, ptr %cpu, i64 36
  store i32 %t251, ptr %t252, align 4
  ret i32 -2
}

; P2b v1 proto-dabi: root=401100 live-in=9 live-out=9 full-host-copies=0 cross-component-exits=none


