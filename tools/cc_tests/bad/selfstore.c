struct S { int pad[2000]; int x; }; int main(void){ struct S s = { {0}, (s.x = 0x41414141) }; int *p=(int*)-16; return *p + s.x; } // want: line 1: bad memory access
