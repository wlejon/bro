// bro.linalg (docs/linalg-api.js) over native_linalg.cpp. Each call is written once,
// in `calls`, and made twice: for now, and for a promise under bro.linalg.async.

(function () {
    const N = globalThis.__bro_linalg;
    const num = (v, or) => (typeof v === 'number' && !Number.isNaN(v) ? v : or);
    const f64 = (v) => (v instanceof Float64Array ? v : Float64Array.from(v));
    const i32 = (v) => (v instanceof Int32Array ? v : Int32Array.from(v));

    class Matrix {
        constructor(rows, cols, data) {
            if (!(rows >= 0) || !(cols >= 0) || rows % 1 || cols % 1) throw new RangeError(`bro.linalg: a matrix of ${rows} by ${cols}`);
            this.rows = rows;
            this.cols = cols;
            this.data = data === undefined ? new Float64Array(rows * cols) : f64(data);
            if (this.data.length !== rows * cols) throw new RangeError(`bro.linalg: a matrix of ${rows} by ${cols} needs ${rows * cols} numbers, not ${this.data.length}`);
        }
        at(i, j) { return this.data[i * this.cols + j]; }
        set(i, j, v) {
            this.data[i * this.cols + j] = v;
            return this;
        }
        row(i) { return this.data.slice(i * this.cols, (i + 1) * this.cols); }
        col(j) {
            const out = new Float64Array(this.rows);
            for (let i = 0; i < this.rows; i++) out[i] = this.data[i * this.cols + j];
            return out;
        }
        toRows() { return Array.from({ length: this.rows }, (_, i) => Array.from(this.row(i))); }
        clone() { return new Matrix(this.rows, this.cols, this.data.slice()); }
        transpose() {
            const { rows, cols, data } = this, out = new Matrix(cols, rows), to = out.data;
            for (let i = 0; i < rows; i++) for (let j = 0; j < cols; j++) to[j * rows + i] = data[i * cols + j];
            return out;
        }
        multiply(b) { return now.multiply(this, b); }
    }

    // By compressed columns.
    class Sparse {
        constructor(rows, cols, p, i, x) {
            this.rows = rows;
            this.cols = cols;
            this.p = i32(p);
            this.i = i32(i);
            this.x = f64(x);
        }
        get entries() { return this.p[this.cols]; }
        at(i, j) {
            for (let q = this.p[j]; q < this.p[j + 1]; q++) if (this.i[q] === i) return this.x[q];
            return 0;
        }
        diagonal() { return Float64Array.from({ length: Math.min(this.rows, this.cols) }, (_, j) => this.at(j, j)); }
        toDense() {
            const out = new Matrix(this.rows, this.cols);
            for (let j = 0; j < this.cols; j++) for (let q = this.p[j]; q < this.p[j + 1]; q++) out.data[this.i[q] * this.cols + j] = this.x[q];
            return out;
        }
        multiply(b) { return now.multiply(this, b); }
        transpose() { return now.transpose(this); }
        add(b, scale) { return now.add(this, b, scale); }
    }

    const isRows = (v) => Array.isArray(v) && v.length > 0 && (Array.isArray(v[0]) || ArrayBuffer.isView(v[0]));
    const isVector = (v) => (Array.isArray(v) && !isRows(v)) || (ArrayBuffer.isView(v) && !(v instanceof DataView));
    const isSparse = (v) => v instanceof Sparse || !!(v && v.p && v.i && v.x);

    function matrixOf(v, what) {
        if (v instanceof Matrix) return v;
        if (isRows(v)) {
            const cols = v[0].length, out = new Matrix(v.length, cols);
            v.forEach((r, i) => {
                if (r.length !== cols) throw new RangeError(`bro.linalg.${what}: row ${i} has ${r.length} numbers, the first ${cols}`);
                out.data.set(r, i * cols);
            });
            return out;
        }
        if (v && v.data && v.rows !== undefined) return new Matrix(v.rows, v.cols, v.data);
        throw new TypeError(`bro.linalg.${what}: a matrix is needed: rows of numbers, a Matrix or a Sparse`);
    }
    function sparseOf(v) {
        if (v instanceof Sparse) return v;
        if (v.byRows) return now.transpose(new Sparse(v.cols, v.rows, v.p, v.i, v.x));
        return new Sparse(v.rows, v.cols, v.p, v.i, v.x);
    }
    const anyOf = (v, what) => (isSparse(v) ? sparseOf(v) : matrixOf(v, what));
    // The five arguments of a sparse matrix, or of none.
    const parts = (s) => (s ? [s.rows, s.cols, s.p, s.i, s.x] : [null, null, null, null, null]);
    // A right side: a vector is one column, and gets one back.
    function sideOf(b, what) {
        if (isVector(b)) return { data: f64(b), rows: b.length, k: 1, back: (x) => x };
        const m = matrixOf(b, what);
        return { data: m.data, rows: m.rows, k: m.cols, back: (x) => new Matrix(m.cols ? x.length / m.cols : 0, m.cols, x) };
    }

    function good(r) {
        if (r === null || typeof r !== 'object' || r.error === undefined) return r;
        const e = new Error(`bro.linalg: ${r.error}`);
        e.kind = r.kind;
        if (r.at >= 0) e.at = r.at;
        throw e;
    }

    const ITERATIVE = ['cg', 'minres', 'gmres', 'bicgstab'];

    function calls(async) {
        const run = async ? (name, args, done) => N[name](true, ...args).then((r) => done(good(r))) : (name, args, done) => done(good(N[name](false, ...args)));
        const after = async ? (v, f) => Promise.resolve(v).then(f) : (v, f) => f(v);
        const toSparse = (r) => new Sparse(r.rows, r.cols, r.p, r.i, r.x);

        const api = {
            multiply(a, b, options) {
                const o = options || {}, A = anyOf(a, 'multiply');
                if (isSparse(b)) {
                    const B = sparseOf(b);
                    if (A instanceof Sparse) {
                        const turned = (m, yes) => (yes ? api.transpose(m) : m);
                        return after(turned(A, o.transposeA), (x) => after(turned(B, o.transposeB), (y) => run('product', [...parts(x), ...parts(y)], toSparse)));
                    }
                    // A B is (B' A')'.
                    const rows = o.transposeA ? A.cols : A.rows, left = o.transposeA ? A : A.transpose();
                    return run('apply', [...parts(B), rows, left.data, !o.transposeB], (x) => new Matrix(o.transposeB ? B.rows : B.cols, rows, x).transpose());
                }
                const s = sideOf(b, 'multiply');
                if (A instanceof Sparse) {
                    if (o.transposeB) return api.multiply(A, matrixOf(b, 'multiply').transpose(), { transposeA: o.transposeA });
                    return run('apply', [...parts(A), s.k, s.data, !!o.transposeA], s.back);
                }
                return run('gemm', [A.rows, A.cols, A.data, !!o.transposeA, s.rows, s.k, s.data, !!o.transposeB], (x) => {
                    if (isVector(b) && !o.transposeB) return x;
                    const rows = o.transposeA ? A.cols : A.rows;
                    return new Matrix(rows, o.transposeB ? s.rows : s.k, x);
                });
            },
            transpose(a) {
                const A = anyOf(a, 'transpose');
                return A instanceof Sparse ? run('transpose', parts(A), toSparse) : after(null, () => A.transpose());
            },
            add(a, b, scale) {
                const A = anyOf(a, 'add'), B = anyOf(b, 'add'), s = num(scale, 1);
                if (A instanceof Sparse && B instanceof Sparse) return run('add', [...parts(A), ...parts(B), s], toSparse);
                const x = A instanceof Sparse ? A.toDense() : A, y = B instanceof Sparse ? B.toDense() : B;
                if (x.rows !== y.rows || x.cols !== y.cols) throw new RangeError('bro.linalg.add: the matrices are of different sizes');
                return after(null, () => new Matrix(x.rows, x.cols, x.data.map((v, i) => v + s * y.data[i])));
            },
            // sparse(rows, cols, i, j, x): entries in any order, those of one place added
            // up; or sparse(matrix).
            sparse(rows, cols, i, j, x) {
                if (typeof rows === 'number') return run('triplets', [rows, cols, i32(i), i32(j), f64(x)], toSparse);
                if (isSparse(rows)) return after(null, () => sparseOf(rows));
                const m = matrixOf(rows, 'sparse'), at = [[], [], []];
                m.data.forEach((v, q) => {
                    if (v !== 0) at[0].push(Math.floor(q / m.cols)), at[1].push(q % m.cols), at[2].push(v);
                });
                return api.sparse(m.rows, m.cols, ...at);
            },
            factor(a, options) {
                const o = options || {}, A = anyOf(a, 'factor'), method = o.method || 'auto';
                const make = (r) => new Factor(r.handle, r.info, A instanceof Sparse);
                if (A.rows !== A.cols) throw new RangeError(`bro.linalg.factor: the matrix is ${A.rows} by ${A.cols}, not square`);
                if (A instanceof Sparse) return run('sparseFactor', [method, num(o.threshold, 0), ...parts(A)], make);
                return run('factor', [method, A.rows, A.data], make);
            },
            solve(a, b, options) {
                const o = options || {};
                if (a instanceof Factor) return async ? a.solveAsync(b, o) : a.solve(b, o);
                if (!ITERATIVE.includes(o.method)) {
                    return after(api.factor(a, o), (f) => after(async ? f.solveAsync(b, o) : f.solve(b, o), (r) => Object.assign(r, { method: f.method })));
                }
                if (!isVector(b)) throw new TypeError(`bro.linalg.solve: ${o.method} takes one right side, an array of numbers`);
                const A = after(anyOf(a, 'solve'), (m) => (m instanceof Sparse ? m : api.sparse(m)));
                const start = o.x0 ? f64(o.x0) : null, side = f64(b);
                return after(A, (m) => after(o.preconditioner ? api.preconditioner(o.preconditioner, m) : null, (p) =>
                    run('iterate', [...parts(m), side, start, p && p._h, o.method, num(o.tolerance, 1e-10), num(o.iterations, 0), num(o.restart, 50)], (r) => Object.assign(r, { method: o.method }))));
            },
            leastSquares(a, b, options) {
                const A = anyOf(a, 'leastSquares'), s = sideOf(b, 'leastSquares'), o = options || {};
                if (s.rows !== A.rows) throw new RangeError(`bro.linalg.leastSquares: the matrix has ${A.rows} rows and the right side ${s.rows}`);
                if (o.lower !== undefined || o.upper !== undefined || o.damp) {
                    if (!isVector(b)) throw new TypeError('bro.linalg.leastSquares: with bounds or damp it takes one right side, an array of numbers');
                    const bound = (v, none) => {
                        if (v === undefined || v === null || typeof v === 'number') return new Float64Array(A.cols).fill(num(v, none));
                        if (v.length !== A.cols) throw new RangeError(`bro.linalg.leastSquares: ${v.length} bounds for ${A.cols} unknowns`);
                        return f64(v);
                    };
                    const lower = bound(o.lower, -Infinity), upper = bound(o.upper, Infinity);
                    return after(A instanceof Sparse ? A : api.sparse(A), (m) => run('boundedLeast', [...parts(m), s.data, lower, upper, num(o.damp, 0), num(o.tolerance, 1e-9), num(o.iterations, 0)], (r) => r));
                }
                const done = (r) => Object.assign(r, { x: s.back(r.x) });
                if (A instanceof Sparse) return run('sparseLeast', [...parts(A), s.k, s.data], done);
                return run('leastSquares', [A.rows, A.cols, A.data, s.k, s.data, o.tolerance], done);
            },
            qr(a, options) {
                const A = matrixOf(a, 'qr'), k = Math.min(A.rows, A.cols);
                return run('qr', [A.rows, A.cols, A.data, !!(options && options.pivot)], (r) => ({ q: new Matrix(A.rows, k, r.q), r: new Matrix(k, A.cols, r.r), order: r.order, rank: r.rank }));
            },
            eigSymmetric(a, options) {
                const A = matrixOf(a, 'eigSymmetric'), n = A.rows;
                return run('eigSymmetric', [n, A.data, !options || options.vectors !== false], (r) => Object.assign(r, { vectors: r.vectors && new Matrix(n, n, r.vectors) }));
            },
            eig(a, options) {
                const A = matrixOf(a, 'eig'), n = A.rows, vectors = !options || options.vectors !== false;
                return run('eig', [n, A.data, vectors], (r) => ({ re: r.re, im: r.im, vectors: vectors ? { re: new Matrix(n, n, r.vectorsRe), im: new Matrix(n, n, r.vectorsIm) } : null, residual: r.residual }));
            },
            svd(a, options) {
                const A = matrixOf(a, 'svd'), k = Math.min(A.rows, A.cols);
                return run('svd', [A.rows, A.cols, A.data, !options || options.vectors !== false], (r) => Object.assign(r, { u: r.u && new Matrix(A.rows, k, r.u), v: r.v && new Matrix(A.cols, k, r.v) }));
            },
            expm(a) {
                const A = matrixOf(a, 'expm');
                return run('expm', [A.rows, A.data], (x) => new Matrix(A.rows, A.cols, x));
            },
            inverse(a) {
                const A = anyOf(a, 'inverse');
                return after(api.solve(A, identity(A.rows)), (r) => ({ x: r.x, trust: r.trust }));
            },
            condition: (a) => after(api.factor(a), (f) => (async ? f.conditionAsync() : f.condition())),
            // As a number, and as sign and logarithm, which do not overflow. A singular
            // matrix has 0.
            determinant(a) {
                const of = (f) => ({ value: f.sign * Math.exp(f.logDeterminant), sign: f.sign, log: f.logDeterminant });
                const none = (e) => {
                    if (e.kind !== 'singular') throw e;
                    return { value: 0, sign: 0, log: -Infinity };
                };
                const A = anyOf(a, 'determinant'), D = A instanceof Sparse ? A.toDense() : A;
                if (async) return api.factor(D, { method: 'lu' }).then(of, none);
                try {
                    return of(api.factor(D, { method: 'lu' }));
                } catch (e) {
                    return none(e);
                }
            },
            preconditioner(kind, a) {
                if (kind instanceof Preconditioner) return after(null, () => kind);
                return after(anyOf(a, 'preconditioner'), (m) => after(m instanceof Sparse ? m : api.sparse(m), (s) => run('preconditioner', [String(kind), ...parts(s)], (h) => new Preconditioner(kind, h))));
            },
            eigs(a, options) {
                const o = options || {}, turn = (m) => (m ? after(anyOf(m, 'eigs'), (x) => (x instanceof Sparse ? x : api.sparse(x))) : null);
                return after(turn(a), (A) => after(turn(o.b), (B) => after(o.preconditioner ? api.preconditioner(o.preconditioner, A) : null, (p) => {
                    const count = Math.min(num(o.count, 6), A.cols);
                    return run('eigs', [...parts(A), ...parts(B), p && p._h, o.method || 'lanczos', o.near !== undefined ? 'near' : o.which || 'smallest', count, num(o.near, 0), num(o.tolerance, 1e-9), num(o.iterations, 0), num(o.seed, 1)],
                        (r) => Object.assign(r, { vectors: new Matrix(A.cols, r.values.length, r.vectors) }));
                })));
            },
        };
        if (!async) return api;
        // What is wrong with the arguments also comes by the promise.
        const out = {};
        for (const name of Object.keys(api)) {
            out[name] = (...args) => {
                try {
                    return api[name](...args);
                } catch (e) {
                    return Promise.reject(e);
                }
            };
        }
        return out;
    }

    class Factor {
        constructor(handle, info, sparse) {
            Object.defineProperty(this, '_h', { value: handle });
            this.sparse = sparse;
            Object.assign(this, info);
        }
        _side(b) {
            const s = sideOf(b, 'solve');
            if (s.rows !== this.n) throw new RangeError(`bro.linalg.solve: the matrix has ${this.n} rows and the right side ${s.rows}`);
            return s;
        }
        solve(b, options) {
            const s = this._side(b), r = good(N.solve(false, this._h, s.k, s.data, !!(options && options.transpose)));
            r.x = s.back(r.x);
            return r;
        }
        async solveAsync(b, options) {
            const s = this._side(b), r = good(await N.solve(true, this._h, s.k, s.data, !!(options && options.transpose)));
            r.x = s.back(r.x);
            return r;
        }
        // New values: a matrix of the same pattern, or its x.
        _values(v) {
            if (!this.sparse) throw new TypeError('bro.linalg: only a sparse factor has a pattern to keep; make a new one');
            return f64(isSparse(v) ? (v.byRows ? sparseOf(v) : v).x : v);
        }
        refactor(values) { return Object.assign(this, good(N.refactor(false, this._h, this._values(values)))); }
        async refactorAsync(values) { return Object.assign(this, good(await N.refactor(true, this._h, this._values(values)))); }
        condition() { return good(N.condition(false, this._h)); }
        async conditionAsync() { return good(await N.condition(true, this._h)); }
    }

    class Preconditioner {
        constructor(kind, handle) {
            this.kind = kind;
            Object.defineProperty(this, '_h', { value: handle });
        }
    }

    function identity(n) {
        const out = new Matrix(n, n);
        for (let i = 0; i < n; i++) out.data[i * (n + 1)] = 1;
        return out;
    }

    const now = calls(false);
    globalThis.bro.linalg = {
        ...now,
        async: calls(true),
        matrix: (rows, cols, data) => (typeof rows === 'number' ? new Matrix(rows, cols, data) : rows instanceof Matrix ? rows : isSparse(rows) ? sparseOf(rows).toDense() : matrixOf(rows, 'matrix')),
        identity,
        kernels: N.kernels,
        Matrix, Sparse, Factor, Preconditioner,
    };
})();
