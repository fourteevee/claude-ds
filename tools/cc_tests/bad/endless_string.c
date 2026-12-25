int main(void){ char *s=(char*)0xfffff; *s=65; printf("%s", s); return 0; } // want: printf %s: bad pointer or length
