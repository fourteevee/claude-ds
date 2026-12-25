int *a[] = { (int *)&a[1], 0 }; int main(void){ return a[0] == 0; } // want: 'a' is used before its size is known
