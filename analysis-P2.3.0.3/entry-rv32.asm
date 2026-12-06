4ff203ce  0111       c.addi     sp, -0x20
4ff203d0  8547       c.li       a5, 1
4ff203d2  06ce       c.swsp     ra, 0x1c(sp)
4ff203d4  22cc       c.swsp     s0, 0x18(sp)
4ff203d6  3ec4       c.swsp     a5, 8(sp)
4ff203d8  3ec6       c.swsp     a5, 0xc(sp)
4ff203da  ef801216   jal        0x28960
4ff203de  19cd       c.beqz     a0, 0x1e
4ff203e0  6165       c.lui      a0, 0x18
4ff203e2  1305056a   addi       a0, a0, 0x6a0
4ff203e6  9700ceff   auipc      ra, 0xffce0
4ff203ea  e78060c5   jalr       ra, ra, -0x3aa
4ff203ee  6165       c.lui      a0, 0x18
4ff203f0  1305056a   addi       a0, a0, 0x6a0
4ff203f4  9700ceff   auipc      ra, 0xffce0
4ff203f8  e78080c4   jalr       ra, ra, -0x3b8
4ff203fc  97c10200   auipc      gp, 0x2c
4ff20400  93814188   addi       gp, gp, -0x77c
4ff20404  8567       c.lui      a5, 1
4ff20406  93870703   addi       a5, a5, 0x30
4ff2040a  f3a7177c   csrrs      a5, 1985, a5
4ff2040e  b707f24f   lui        a5, 0x4ff20
4ff20412  93870700   mv         a5, a5
4ff20416  93e73700   ori        a5, a5, 3
4ff2041a  73905730   csrw       mtvec, a5
4ff2041e  b707f24f   lui        a5, 0x4ff20
4ff20422  93870704   addi       a5, a5, 0x40
4ff20426  73907730   csrw       775, a5
4ff2042a  0145       c.li       a0, 0
4ff2042c  9700ceff   auipc      ra, 0xffce0
4ff20430  e780c0be   jalr       ra, ra, -0x414
4ff20434  2a84       c.mv       s0, a0
4ff20436  0545       c.li       a0, 1
4ff20438  22c4       c.swsp     s0, 8(sp)
4ff2043a  9700ceff   auipc      ra, 0xffce0
4ff2043e  e780e0bd   jalr       ra, ra, -0x422
4ff20442  2a87       c.mv       a4, a0
4ff20444  b747f74f   lui        a5, 0x4ff74
4ff20448  37c5f54f   lui        a0, 0x4ff5c
4ff2044c  938787bb   addi       a5, a5, -0x448
4ff20450  13060522   addi       a2, a0, 0x220
4ff20454  3386c740   sub        a2, a5, a2
4ff20458  13050522   addi       a0, a0, 0x220
4ff2045c  8145       c.li       a1, 0
4ff2045e  3ac6       c.swsp     a4, 0xc(sp)
4ff20460  9700ceff   auipc      ra, 0xffce0
4ff20464  e78080e0   jalr       ra, ra, -0x1f8
4ff20468  9547       c.li       a5, 5
4ff2046a  6303f402   beq        s0, a5, 0x26
4ff2046e  37851050   lui        a0, 0x50108
4ff20472  b7871050   lui        a5, 0x50108
4ff20476  13060508   addi       a2, a0, 0x80
4ff2047a  93870708   addi       a5, a5, 0x80
4ff2047e  3386c740   sub        a2, a5, a2
4ff20482  13050508   addi       a0, a0, 0x80
4ff20486  8145       c.li       a1, 0
4ff20488  9700ceff   auipc      ra, 0xffce0
4ff2048c  e78000de   jalr       ra, ra, -0x220
4ff20490  ef307247   jal        0x23c76
4ff20494  6920       c.jal      0x8a
4ff20496  eff0101c   jal        0xf9c0
4ff2049a  eff08043   jal        0xf438
4ff2049e  0537       c.jal      -0xe0
4ff204a0  ef60f170   jal        0x16f0e
4ff204a4  efa04143   jal        0x1a434
4ff204a8  05e9       c.bnez     a0, 0x30
4ff204aa  ef70e126   jal        0x1726e
4ff204ae  29e5       c.bnez     a0, 0x4a
4ff204b0  ef70a126   jal        0x1726a
4ff204b4  2800       c.addi4spn a0, sp, 8
4ff204b6  97000ef8   auipc      ra, 0xf80e0
4ff204ba  e780c054   jalr       ra, ra, 0x54c
4ff204be  732740f1   csrr       a4, mhartid
4ff204c2  b7772448   lui        a5, 0x48247
4ff204c6  0a07       c.slli     a4, 2
4ff204c8  93874703   addi       a5, a5, 0x34
4ff204cc  6244       c.lwsp     s0, 0x18(sp)
