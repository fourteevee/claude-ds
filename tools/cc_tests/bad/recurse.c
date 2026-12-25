int f(int n){ return f(n+1)+1; } int main(void){ return f(0); } // want: line 1: stack overflow
