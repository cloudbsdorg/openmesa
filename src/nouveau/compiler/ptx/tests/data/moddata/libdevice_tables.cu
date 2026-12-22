__global__ void kexp(double *y, const double *x) { y[0] = exp(x[0]); y[1] = log(x[1]); y[2] = sin(x[2]); y[3] = atan(x[3]); }
