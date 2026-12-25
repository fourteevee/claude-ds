int main(void){ int *p=(int*)0x7fffffff; return *p; } // want: line 1: bad memory access
