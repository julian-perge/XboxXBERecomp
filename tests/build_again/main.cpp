extern "C" int FromC(void);
int FromCpp();
int FromLast();
int FromLibrary();
int FromMade();

int main() { return FromLibrary() + FromC() + FromCpp() + FromMade() + FromLast() == 15 ? 0 : 1; }
