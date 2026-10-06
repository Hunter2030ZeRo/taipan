; ModuleID = 'taipan'
source_filename = "taipan"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-pc-linux-gnu"

@.print.string = private unnamed_addr constant [6 x i8] c"hello\00", align 1
@.print.string.1 = private unnamed_addr constant [6 x i8] c"early\00", align 1
@.print.string.2 = private unnamed_addr constant [10 x i8] c"continued\00", align 1
@.print.string.3 = private unnamed_addr constant [4 x i8] c"yes\00", align 1
@.print.string.4 = private unnamed_addr constant [3 x i8] c"no\00", align 1
@.print.string.5 = private unnamed_addr constant [11 x i8] c"outer else\00", align 1
@.print.string.6 = private unnamed_addr constant [13 x i8] c"nested early\00", align 1
@.print.string.7 = private unnamed_addr constant [16 x i8] c"nested continue\00", align 1
@.print.string.8 = private unnamed_addr constant [7 x i8] c"joined\00", align 1
@.print.string.9 = private unnamed_addr constant [10 x i8] c"recursive\00", align 1

define i32 @main() {
entry:
  call void @greet()
  call void @stop(i1 true)
  call void @stop(i1 false)
  call void @choose(i1 true)
  call void @choose(i1 false)
  call void @nested(i1 true, i1 true)
  call void @nested(i1 true, i1 false)
  call void @nested(i1 false, i1 true)
  call void @recurse(i1 true)
  call void @__taipan_print(i32 1, i64 42, ptr null, i64 0)
  ret i32 0
}

define void @greet() {
entry:
  call void @__taipan_print(i32 4, i64 0, ptr @.print.string, i64 5)
  ret void
}

define void @stop(i1 %0) {
entry:
  br i1 %0, label %block1, label %block2

block1:                                           ; preds = %entry
  call void @__taipan_print(i32 4, i64 0, ptr @.print.string.1, i64 5)
  ret void

block2:                                           ; preds = %entry
  br label %block3

block3:                                           ; preds = %block2
  call void @__taipan_print(i32 4, i64 0, ptr @.print.string.2, i64 9)
  ret void
}

define void @choose(i1 %0) {
entry:
  br i1 %0, label %block1, label %block2

block1:                                           ; preds = %entry
  call void @__taipan_print(i32 4, i64 0, ptr @.print.string.3, i64 3)
  ret void

block2:                                           ; preds = %entry
  call void @__taipan_print(i32 4, i64 0, ptr @.print.string.4, i64 2)
  ret void
}

define void @nested(i1 %0, i1 %1) {
entry:
  br i1 %0, label %block1, label %block2

block1:                                           ; preds = %entry
  br i1 %1, label %block3, label %block4

block2:                                           ; preds = %entry
  call void @__taipan_print(i32 4, i64 0, ptr @.print.string.5, i64 10)
  br label %block6

block3:                                           ; preds = %block1
  call void @__taipan_print(i32 4, i64 0, ptr @.print.string.6, i64 12)
  ret void

block4:                                           ; preds = %block1
  br label %block5

block5:                                           ; preds = %block4
  call void @__taipan_print(i32 4, i64 0, ptr @.print.string.7, i64 15)
  br label %block6

block6:                                           ; preds = %block5, %block2
  call void @__taipan_print(i32 4, i64 0, ptr @.print.string.8, i64 6)
  ret void
}

define void @recurse(i1 %0) {
entry:
  br i1 %0, label %block1, label %block2

block1:                                           ; preds = %entry
  call void @recurse(i1 false)
  ret void

block2:                                           ; preds = %entry
  br label %block3

block3:                                           ; preds = %block2
  call void @__taipan_print(i32 4, i64 0, ptr @.print.string.9, i64 9)
  ret void
}

declare void @__taipan_print(i32, i64, ptr, i64)
