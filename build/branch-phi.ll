; ModuleID = 'taipan'
source_filename = "taipan"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-pc-linux-gnu"

define i32 @choose_phi(i1 %0) {
entry:
  br i1 %0, label %block2, label %block3

block1:                                           ; preds = %block3, %block2
  %1 = phi i32 [ 41, %block2 ], [ 42, %block3 ]
  ret i32 %1

block2:                                           ; preds = %entry
  br label %block1

block3:                                           ; preds = %entry
  br label %block1
}
