; ModuleID = 'taipan'
source_filename = "taipan"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-pc-linux-gnu"

@.print.string = private unnamed_addr constant [6 x i8] c"inner\00", align 1
@.print.string.1 = private unnamed_addr constant [5 x i8] c"zero\00", align 1
@.print.string.2 = private unnamed_addr constant [12 x i8] c"fallthrough\00", align 1
@.print.string.3 = private unnamed_addr constant [9 x i8] c"selected\00", align 1
@.print.string.4 = private unnamed_addr constant [7 x i8] c"joined\00", align 1
@.print.string.5 = private unnamed_addr constant [4 x i8] c"yes\00", align 1
@.print.string.6 = private unnamed_addr constant [9 x i8] c"continue\00", align 1
@.print.string.7 = private unnamed_addr constant [10 x i8] c"condition\00", align 1

define i32 @main() {
entry:
  %0 = call i32 @positive(i32 42)
  %1 = sext i32 %0 to i64
  call void @__taipan_print(i32 0, i64 %1, ptr null, i64 0)
  %2 = call i32 @positive(i32 -1)
  %3 = sext i32 %2 to i64
  call void @__taipan_print(i32 0, i64 %3, ptr null, i64 0)
  %4 = call i32 @nested(i1 true, i32 2)
  %5 = sext i32 %4 to i64
  call void @__taipan_print(i32 0, i64 %5, ptr null, i64 0)
  %6 = call i32 @nested(i1 true, i32 0)
  %7 = sext i32 %6 to i64
  call void @__taipan_print(i32 0, i64 %7, ptr null, i64 0)
  %8 = call i32 @nested(i1 false, i32 2)
  %9 = sext i32 %8 to i64
  call void @__taipan_print(i32 0, i64 %9, ptr null, i64 0)
  %10 = call i32 @observe(i1 true)
  %11 = sext i32 %10 to i64
  call void @__taipan_print(i32 0, i64 %11, ptr null, i64 0)
  %12 = call i32 @observe(i1 false)
  %13 = sext i32 %12 to i64
  call void @__taipan_print(i32 0, i64 %13, ptr null, i64 0)
  %14 = call i32 @early(i1 true)
  %15 = sext i32 %14 to i64
  call void @__taipan_print(i32 0, i64 %15, ptr null, i64 0)
  %16 = call i32 @early(i1 false)
  %17 = sext i32 %16 to i64
  call void @__taipan_print(i32 0, i64 %17, ptr null, i64 0)
  %18 = call i32 @no_else(i1 true)
  %19 = sext i32 %18 to i64
  call void @__taipan_print(i32 0, i64 %19, ptr null, i64 0)
  %20 = call i32 @no_else(i1 false)
  %21 = sext i32 %20 to i64
  call void @__taipan_print(i32 0, i64 %21, ptr null, i64 0)
  %22 = call i32 @partial(i1 true)
  %23 = sext i32 %22 to i64
  call void @__taipan_print(i32 0, i64 %23, ptr null, i64 0)
  %24 = call i32 @partial(i1 false)
  %25 = sext i32 %24 to i64
  call void @__taipan_print(i32 0, i64 %25, ptr null, i64 0)
  %26 = call i32 @from_call(i32 1)
  %27 = sext i32 %26 to i64
  call void @__taipan_print(i32 0, i64 %27, ptr null, i64 0)
  %28 = call i32 @from_call(i32 -1)
  %29 = sext i32 %28 to i64
  call void @__taipan_print(i32 0, i64 %29, ptr null, i64 0)
  ret i32 0
}

define i32 @positive(i32 %0) {
entry:
  %1 = icmp sgt i32 %0, 0
  br i1 %1, label %block1, label %block2

block1:                                           ; preds = %entry
  ret i32 %0

block2:                                           ; preds = %entry
  ret i32 0
}

define i32 @nested(i1 %0, i32 %1) {
entry:
  br i1 %0, label %block1, label %block2

block1:                                           ; preds = %entry
  %2 = icmp sgt i32 %1, 0
  br i1 %2, label %block3, label %block4

block2:                                           ; preds = %entry
  %3 = sub i32 %1, 1
  ret i32 %3

block3:                                           ; preds = %block1
  %4 = add i32 %1, 1
  call void @__taipan_print(i32 4, i64 0, ptr @.print.string, i64 5)
  ret i32 %4

block4:                                           ; preds = %block1
  call void @__taipan_print(i32 4, i64 0, ptr @.print.string.1, i64 4)
  ret i32 0
}

define i32 @observe(i1 %0) {
entry:
  br i1 %0, label %block1, label %block2

block1:                                           ; preds = %entry
  call void @__taipan_print(i32 0, i64 1, ptr null, i64 0)
  br label %block3

block2:                                           ; preds = %entry
  call void @__taipan_print(i32 0, i64 2, ptr null, i64 0)
  br label %block3

block3:                                           ; preds = %block2, %block1
  call void @__taipan_print(i32 0, i64 10, ptr null, i64 0)
  ret i32 10
}

define i32 @early(i1 %0) {
entry:
  br i1 %0, label %block1, label %block2

block1:                                           ; preds = %entry
  ret i32 7

block2:                                           ; preds = %entry
  br label %block3

block3:                                           ; preds = %block2
  call void @__taipan_print(i32 4, i64 0, ptr @.print.string.2, i64 11)
  ret i32 9
}

define i32 @no_else(i1 %0) {
entry:
  br i1 %0, label %block1, label %block2

block1:                                           ; preds = %entry
  call void @__taipan_print(i32 4, i64 0, ptr @.print.string.3, i64 8)
  br label %block3

block2:                                           ; preds = %entry
  br label %block3

block3:                                           ; preds = %block2, %block1
  call void @__taipan_print(i32 4, i64 0, ptr @.print.string.4, i64 6)
  ret i32 0
}

define i32 @partial(i1 %0) {
entry:
  br i1 %0, label %block1, label %block2

block1:                                           ; preds = %entry
  call void @__taipan_print(i32 4, i64 0, ptr @.print.string.5, i64 3)
  br label %block3

block2:                                           ; preds = %entry
  ret i32 8

block3:                                           ; preds = %block1
  call void @__taipan_print(i32 4, i64 0, ptr @.print.string.6, i64 8)
  ret i32 6
}

define i32 @from_call(i32 %0) {
entry:
  %1 = call i1 @condition(i32 %0)
  br i1 %1, label %block1, label %block2

block1:                                           ; preds = %entry
  ret i32 1

block2:                                           ; preds = %entry
  ret i32 2
}

define i1 @condition(i32 %0) {
entry:
  call void @__taipan_print(i32 4, i64 0, ptr @.print.string.7, i64 9)
  %1 = icmp sgt i32 %0, 0
  ret i1 %1
}

declare void @__taipan_print(i32, i64, ptr, i64)
