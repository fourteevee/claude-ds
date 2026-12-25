int f(int n){ int b[4000]; b[0]=n; return f(n+1)+b[0]; } int main(void){ return f(0); } // want: line 1: stack overflow
