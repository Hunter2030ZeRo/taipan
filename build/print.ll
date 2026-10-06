; ModuleID = 'taipan'
source_filename = "taipan"
target datalayout = "e-m:e-p270:32:32-p271:32:32-p272:64:64-i64:64-i128:128-f80:128-n8:16:32:64-S128"
target triple = "x86_64-pc-linux-gnu"

@.print.string = private unnamed_addr constant [6 x i8] c"hello\00", align 1
@.print.string.1 = private unnamed_addr constant [16 x i8] c"\EC\95\88\EB\85\95\ED\95\98\EC\84\B8\EC\9A\94\00", align 1
@.print.string.2 = private unnamed_addr constant [1 x i8] zeroinitializer, align 1
@.print.string.3 = private unnamed_addr constant [24 x i8] c"don't \22quote\22 # 100% %n\00", align 1
@.print.string.4 = private unnamed_addr constant [4 x i8] c"A\00B\00", align 1
@.print.string.5 = private unnamed_addr constant [2 x i8] zeroinitializer, align 1
@.print.string.6 = private unnamed_addr constant [6 x i8] c"\00\EB\81\9D\00\00", align 1
@.print.string.7 = private unnamed_addr constant [23 x i8] c"line\0Acarriage\0Dtab\09end\\\00", align 1

define i32 @main() {
entry:
  call void @__taipan_print(i32 0, i64 -2147483648, ptr null, i64 0)
  call void @__taipan_print(i32 1, i64 -9223372036854775808, ptr null, i64 0)
  call void @__taipan_print(i32 2, i64 4294967295, ptr null, i64 0)
  call void @__taipan_print(i32 3, i64 1, ptr null, i64 0)
  call void @__taipan_print(i32 3, i64 0, ptr null, i64 0)
  call void @__taipan_print(i32 1, i64 42, ptr null, i64 0)
  call void @__taipan_print(i32 1, i64 3, ptr null, i64 0)
  %0 = call i32 @next(i32 4)
  %1 = sext i32 %0 to i64
  call void @__taipan_print(i32 0, i64 %1, ptr null, i64 0)
  call void @__taipan_print(i32 4, i64 0, ptr @.print.string, i64 5)
  call void @__taipan_print(i32 4, i64 0, ptr @.print.string.1, i64 15)
  call void @__taipan_print(i32 4, i64 0, ptr @.print.string.2, i64 0)
  call void @__taipan_print(i32 4, i64 0, ptr @.print.string.3, i64 23)
  call void @__taipan_print(i32 4, i64 0, ptr @.print.string.4, i64 3)
  call void @__taipan_print(i32 4, i64 0, ptr @.print.string.5, i64 1)
  call void @__taipan_print(i32 4, i64 0, ptr @.print.string.6, i64 5)
  call void @__taipan_print(i32 4, i64 0, ptr @.print.string.7, i64 22)
  ret i32 0
}

define i32 @next(i32 %0) {
entry:
  %1 = mul i32 %0, 2
  ret i32 %1
}

declare void @__taipan_print(i32, i64, ptr, i64)
