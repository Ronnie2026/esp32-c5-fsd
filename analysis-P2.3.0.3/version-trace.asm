Direct JAL destinations in brackets are the instruction address plus the encoded displacement.

Route registration arguments and call
480a6b26  b7660848    lui          a3, 0x48086
480a6b2a  b7c52248    lui          a1, 0x4822c
480a6b2e  138504a9    addi         a0, s1, -0x570
480a6b32  9386e64e    addi         a3, a3, 0x4ee
480a6b36  9385852c    addi         a1, a1, 0x2c8
480a6b3a  0147        c.li         a4, 0
480a6b3c  0546        c.li         a2, 1
480a6b3e  efb0ddab    jal          -0x24544 [0x480825fa]

Status route handler and conditional refresh call
480864ee  1971        c.addi16sp   sp, -0x80
480864f0  86de        c.swsp       ra, 0x7c(sp)
480864f2  a2dc        c.swsp       s0, 0x78(sp)
480864f4  ef10ca9a    jal          -0x5ee54 [0x480276a0]
480864f8  2a84        c.mv         s0, a0
480864fa  97b0e907    auipc        ra, 0x7e9b
480864fe  e7800051    jalr         ra, ra, 0x510
48086502  8547        c.li         a5, 1
48086504  02d4        c.swsp       zero, 0x28(sp)
48086506  8146        c.li         a3, 0
48086508  0147        c.li         a4, 0
4808650a  22d2        c.swsp       s0, 0x24(sp)
4808650c  02d0        c.swsp       zero, 0x20(sp)
4808650e  02d6        c.swsp       zero, 0x2c(sp)
48086510  02d8        c.swsp       zero, 0x30(sp)
48086512  02da        c.swsp       zero, 0x34(sp)
48086514  02dc        c.swsp       zero, 0x38(sp)
48086516  02de        c.swsp       zero, 0x3c(sp)
48086518  82c0        c.swsp       zero, 0x40(sp)
4808651a  82c2        c.swsp       zero, 0x44(sp)
4808651c  82c4        c.swsp       zero, 0x48(sp)
4808651e  b6cc        c.swsp       a3, 0x58(sp)
48086520  bace        c.swsp       a4, 0x5c(sp)
48086522  aac8        c.swsp       a0, 0x50(sp)
48086524  aeca        c.swsp       a1, 0x54(sp)
48086526  2304f102    sb           a5, 0x28(sp)
4808652a  3734f74f    lui          s0, 0x4ff73
4808652e  83470461    lbu          a5, 0x610(s0)
48086532  0f003002    fence        r, rw
48086536  63890714    beqz         a5, 0x152
4808653a  3734f74f    lui          s0, 0x4ff73
4808653e  8347c460    lbu          a5, 0x60c(s0)
48086542  63860712    beqz         a5, 0x12c
48086546  efe0bbd7    jal          -0x41286 [0x480452c0]
4808654a  6de5        c.bnez       a0, 0xea

Status refresh writes firmwareVersion
48045352  2000        c.addi4spn   s0, sp, 8
48045354  b7952548    lui          a1, 0x48259
48045358  2285        c.mv         a0, s0
4804535a  9385051c    addi         a1, a1, 0x1c0
4804535e  ef705ec3    jal          -0x183cc [0x4802cf92]
48045362  b7552248    lui          a1, 0x48225
48045366  2286        c.mv         a2, s0
48045368  9385456a    addi         a1, a1, 0x6a4
4804536c  13854405    addi         a0, s1, 0x54
48045370  ef207fac    jal          -0xd53a [0x48037e36]
48045374  2285        c.mv         a0, s0
48045376  ef703e91    jal          -0x186ee [0x4802cc88]
