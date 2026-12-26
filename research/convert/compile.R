# Compiles decode.cpp (cached, so this is slow only the first time or after an edit).
compile_decoder <- function(dir) {
  if (!requireNamespace("Rcpp", quietly = TRUE)) stop("run: install.packages(c('arrow', 'Rcpp', 'bit64'))")
  Sys.setenv(PKG_CXXFLAGS = "-std=c++20 -O2", PKG_LIBS = "-lsimdjson -lzstd", USE_CXX20 = "1")
  cache <- file.path(dir, ".cache")
  dir.create(cache, showWarnings = FALSE)
  build <- function() Rcpp::sourceCpp(file.path(dir, "decode.cpp"), cacheDir = cache, env = globalenv())
  # Another R process may be updating the shared cache at this moment; wait and retry once.
  tryCatch(build(), error = function(e) { Sys.sleep(2); build() })
}
