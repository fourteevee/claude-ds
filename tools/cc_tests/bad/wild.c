int a[4]; int main(void){ int *p=a; for(int i=0;;i++) p[i*1000]=i; } // want: line 1: bad memory access
